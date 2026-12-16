#include "../support.hpp"
#include <publisher/publisher.h>
#include <sqlite3.h>
#include <iostream>
#include <sstream>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#endif

namespace fs = std::filesystem;
using namespace std::chrono_literals;

static void require(bool condition, const std::string &message)
{
	if (!condition)
		throw std::runtime_error(message);
}

#ifdef _WIN32
static std::wstring wide(const std::string &text)
{
	int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
		text.c_str(), -1, nullptr, 0);
	require(size > 0, "Cannot convert child argument to UTF-16");
	std::wstring result(static_cast<size_t>(size), L'\0');
	MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.c_str(), -1,
		result.data(), size);
	result.pop_back();
	return result;
}

static std::string utf8(const wchar_t *text)
{
	int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
		nullptr, 0, nullptr, nullptr);
	require(size > 0, "Cannot convert child path to UTF-8");
	std::string result(static_cast<size_t>(size), '\0');
	require(WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1,
		result.data(), size, nullptr, nullptr) != 0,
		"Cannot convert child path to UTF-8");
	result.pop_back();
	return result;
}

static std::wstring quote(const std::string &text)
{
	std::wstring result = L"\"";
	size_t slashes = 0;
	for (wchar_t character : wide(text)) {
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
	return result + L'"';
}
#endif

class Child {
public:
	Child(const std::vector<std::string> &arguments, const fs::path &output,
		const fs::path &error)
	{
#ifdef _WIN32
		SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
		HANDLE out = CreateFileW(output.c_str(), GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
			CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		HANDLE err = CreateFileW(error.c_str(), GENERIC_WRITE,
			FILE_SHARE_READ | FILE_SHARE_WRITE, &security,
			CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (out == INVALID_HANDLE_VALUE ||
		    err == INVALID_HANDLE_VALUE) {
			if (out != INVALID_HANDLE_VALUE)
				CloseHandle(out);
			if (err != INVALID_HANDLE_VALUE)
				CloseHandle(err);
			throw std::runtime_error("Cannot open child output");
		}
		std::wstring command;
		for (const auto &argument : arguments) {
			if (!command.empty())
				command += L' ';
			command += quote(argument);
		}
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
		startup.wShowWindow = SW_HIDE;
		startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
		startup.hStdOutput = out;
		startup.hStdError = err;
		PROCESS_INFORMATION process{};
		/* A new console inherits the ignore-Ctrl-C attribute. */
		BOOL enabled = SetConsoleCtrlHandler(nullptr, FALSE);
		BOOL created = enabled ? CreateProcessW(nullptr, command.data(),
			nullptr, nullptr, TRUE, CREATE_NEW_CONSOLE, nullptr,
			nullptr, &startup, &process) : FALSE;
		CloseHandle(out);
		CloseHandle(err);
		require(enabled != FALSE, "Cannot enable Ctrl-C for CLI child");
		require(created != FALSE, "Cannot start CLI child process");
		process_ = process.hProcess;
		process_id_ = process.dwProcessId;
		CloseHandle(process.hThread);
#else
		int out = open(output.c_str(), O_WRONLY | O_CREAT | O_TRUNC,
			0600);
		int err = open(error.c_str(), O_WRONLY | O_CREAT | O_TRUNC,
			0600);
		if (out < 0 || err < 0) {
			if (out >= 0)
				close(out);
			if (err >= 0)
				close(err);
			throw std::runtime_error("Cannot open child output");
		}
		std::vector<char *> argv;
		for (const auto &argument : arguments)
			argv.push_back(const_cast<char *>(argument.c_str()));
		argv.push_back(nullptr);
		process_ = fork();
		if (process_ == 0) {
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
		require(process_ > 0, "Cannot fork CLI child process");
#endif
	}

	~Child()
	{
		stop();
#ifdef _WIN32
		CloseHandle(process_);
#endif
	}

	void interrupt()
	{
#ifdef _WIN32
		FreeConsole();
		require(AttachConsole(process_id_) != FALSE,
			"Cannot attach to CLI child console");
		BOOL ignored = SetConsoleCtrlHandler(nullptr, TRUE);
		BOOL sent = ignored ?
			GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0) : FALSE;
		FreeConsole();
		AttachConsole(ATTACH_PARENT_PROCESS);
		require(sent != FALSE, "Cannot send child console Ctrl-C");
#else
		require(kill(process_, SIGINT) == 0, "Cannot send SIGINT");
#endif
	}

	bool wait(std::chrono::milliseconds timeout)
	{
		if (exited_)
			return true;
#ifdef _WIN32
		DWORD waited = WaitForSingleObject(process_,
			static_cast<DWORD>(timeout.count()));
		if (waited != WAIT_OBJECT_0)
			return false;
		DWORD status = 0;
		require(GetExitCodeProcess(process_, &status) != FALSE,
			"Cannot read child exit status");
		exit_code = static_cast<int>(status);
		exited_ = true;
#else
		auto deadline = std::chrono::steady_clock::now() + timeout;
		do {
			int status = 0;
			pid_t result = waitpid(process_, &status, WNOHANG);
			if (result == process_) {
				exit_code = WIFEXITED(status) ?
					WEXITSTATUS(status) : -WTERMSIG(status);
				exited_ = true;
				break;
			}
			require(result >= 0 || errno == EINTR,
				"Cannot wait for CLI child process");
			std::this_thread::sleep_for(10ms);
		} while (std::chrono::steady_clock::now() < deadline);
#endif
		return exited_;
	}

	void stop()
	{
		if (exited_)
			return;
#ifdef _WIN32
		TerminateProcess(process_, 255);
		WaitForSingleObject(process_, 5000);
#else
		kill(process_, SIGKILL);
		int status = 0;
		while (waitpid(process_, &status, 0) < 0 && errno == EINTR)
			;
#endif
		exited_ = true;
	}

	int exit_code = -1;

private:
	bool exited_ = false;
#ifdef _WIN32
	HANDLE process_ = nullptr;
	DWORD process_id_ = 0;
#else
	pid_t process_ = -1;
#endif
};

static std::string stable_release()
{
	publisher_release_info info{};
	info.name = "stable";
	publisher_buffer *bytes = nullptr;
	publisher_error error{};
	require(publisher_release_encode(&info, &bytes, &error) == PUBLISHER_OK,
		error.message);
	const char *data =
		static_cast<const char *>(publisher_buffer_data(bytes));
	std::string result(data, publisher_buffer_size(bytes));
	publisher_buffer_free(&bytes);
	return result;
}

static void interrupt_init(const std::string &cli, bool display, bool json)
{
	publisher_test::TemporaryDirectory temporary;
	publisher_test::HttpServer server(temporary.path);
	const std::string path = "/releases/snapshots/stable.bin";
	server.respond(path, 200, stable_release());
	server.gate(path, false, 12s);
	fs::path output = temporary.path / "stdout";
	fs::path error = temporary.path / "stderr";
	std::vector<std::string> arguments{cli, "--progress",
		display ? "always" : "never"};
	if (json)
		arguments.push_back("--json");
	arguments.insert(arguments.end(), {"init",
		(temporary.path / "workspace").u8string(), "--from",
		server.url + "/releases", "--release", "stable"});
	Child child(arguments, output, error);
	bool requested = server.wait_for_request(path, 3s);
	if (!requested) {
		child.stop();
		server.release(path);
		throw std::runtime_error("CLI did not request base release: " +
			publisher_test::read(error));
	}
	if (display && !json) {
		auto deadline = std::chrono::steady_clock::now() + 3s;
		bool visible = false;
		do {
			std::string text = publisher_test::read(error);
			visible = text.find("Reading release metadata") !=
				std::string::npos;
			if (!visible)
				std::this_thread::sleep_for(5ms);
		} while (!visible && std::chrono::steady_clock::now() <
			deadline);
		if (!visible) {
			child.stop();
			server.release(path);
			throw std::runtime_error(
				"Stalled HTTP progress was not visible");
		}
	}
	child.interrupt();
	bool exited = child.wait(3s);
	if (!exited)
		child.stop();
	server.release(path);
	std::string diagnostic = publisher_test::read(error);
	require(exited, "CLI did not cancel before HTTP response release: " +
		diagnostic);
	require(child.exit_code == 130, "Cancelled CLI exit code was " +
		std::to_string(child.exit_code) + ": " + diagnostic);
	require(publisher_test::read(output).empty(),
		"Cancelled CLI mixed progress or success into stdout");
	require(!fs::exists(temporary.path / "workspace"),
		"Cancelled base request created a workspace");
	std::istringstream lines(diagnostic);
	std::string line;
	size_t progress_count = 0;
	size_t transfer_count = 0;
	size_t error_count = 0;
	while (std::getline(lines, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.rfind("{\"error\":", 0) == 0) {
			++error_count;
			require(json, "Human cancellation used JSON");
			require(!line.empty() && line.front() == '{' &&
				line.back() == '}' &&
				line.find("\"error\":\"cancelled\"") !=
				std::string::npos,
				"Cancellation was not JSON: " + line);
			continue;
		}
		if (line.rfind("publisher:", 0) == 0) {
			++error_count;
			require(!json, "JSON cancellation used human output");
			require(line.rfind("publisher: cancelled:", 0) == 0,
				"Cancellation diagnostic was missing: " + line);
			continue;
		}
		if (json) {
			require(line.rfind("{\"progress\":{", 0) == 0 &&
				line.size() > 2 &&
				line.compare(line.size() - 2, 2, "}}") == 0 &&
				line.find("\"completed\":") !=
					std::string::npos &&
				line.find("\"total\":") != std::string::npos,
				"Progress was not JSON: " + line);
			++progress_count;
			if (line.find("\"phase\":\"transfer\"") !=
				std::string::npos) {
				++transfer_count;
				require(line.find("snapshots/stable.bin") !=
					std::string::npos,
					"Transfer progress omitted path");
			}
			continue;
		}
		const char *phases[] = {"Preparing workspace",
			"Reading release metadata", "Reading metadata",
			"Importing release", "Configuring archives"
		};
		bool recognized = false;
		for (const char *phase : phases)
			recognized |= line.find(phase) != std::string::npos;
		require(recognized, "Unexpected stderr output: " + line);
		++progress_count;
		if (line.find("Reading release metadata") !=
		    std::string::npos) {
			++transfer_count;
		}
	}
	require(error_count == 1, "Expected one cancellation diagnostic");
	require(display ? progress_count > 0 : progress_count == 0,
		"CLI ignored progress display setting: " + diagnostic);
	require(!display || transfer_count > 0,
		"Forced progress omitted the stalled HTTP transfer");
}

static void interrupt_direct_add(const std::string &cli)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path source = temporary.path / "Large Game.exe";
	fs::path repository = temporary.path / "files";
	{
		std::ofstream bytes(source, std::ios::binary);
		bytes.seekp(96 * 1024 * 1024 - 1);
		bytes.put('x');
		require(static_cast<bool>(bytes),
			"Cannot create capture fixture");
	}
	fs::path output = temporary.path / "stdout";
	fs::path diagnostic = temporary.path / "stderr";
	Child child({cli, "--json", "--progress", "always", "add",
		source.u8string(), "--repository", repository.u8string()},
		output, diagnostic);
	auto deadline = std::chrono::steady_clock::now() + 5s;
	bool capturing = false;
	while (!capturing && std::chrono::steady_clock::now() < deadline) {
		capturing = publisher_test::read(diagnostic).find(
			"\"phase\":\"capture\"") != std::string::npos;
		if (!capturing) {
			require(!child.wait(0ms),
				"Direct add ended before capture: " +
				publisher_test::read(diagnostic));
			std::this_thread::sleep_for(2ms);
		}
	}
	require(capturing, "Direct add never reported capture progress");
	child.interrupt();
	require(child.wait(5s), "Direct addition did not cancel promptly");
	require(child.exit_code == 130,
		"Direct addition cancellation returned " +
		std::to_string(child.exit_code) + ": " +
		publisher_test::read(diagnostic));
	require(publisher_test::read(output).empty(),
		"Cancelled direct addition printed a successful version");
	require(publisher_test::read(diagnostic).find(
		"\"error\":\"cancelled\"") != std::string::npos,
		"Cancelled direct addition omitted its diagnostic");
	fs::path versions = repository / "versions";
	require(!fs::exists(versions) || fs::is_empty(versions),
		"Cancelled capture published a descriptor");
	require(!fs::exists(repository / ".publisher"),
		"Cancelled direct addition initialized private state");
	publisher_test::write(source, "retry executable bytes");
	Child retry({cli, "--json", "--progress", "never", "add",
		source.u8string(), "--repository", repository.u8string()},
		output, diagnostic);
	require(retry.wait(5s) && retry.exit_code == 0,
		"Retry after cancellation did not succeed: " +
		publisher_test::read(diagnostic));
	require(publisher_test::read(output).find("\"cached\":false") !=
		std::string::npos,
		"Retry after cancellation did not return a direct-add result");
}

static void interrupt_after_publication(const std::string &cli)
{
	publisher_test::TemporaryDirectory temporary;
	fs::path sources = temporary.path / "sources";
	fs::path root = temporary.path / "workspace";
	publisher_test::write(sources / "local.bin", "late cancellation");
	publisher_init_options options{};
	publisher_workspace *workspace = nullptr;
	publisher_error error{};
	require(publisher_workspace_init(root.u8string().c_str(), &options,
		nullptr, nullptr, &workspace, &error) == PUBLISHER_OK,
		error.message);
	publisher_version *version = nullptr;
	std::string files = (root / "files").u8string();
	require(publisher_capture_version(files.c_str(),
		(sources / "local.bin").u8string().c_str(), "local.bin",
		nullptr, PUBLISHER_COMPRESSION_AUTO, nullptr,
		nullptr, &version, &error) == PUBLISHER_OK, error.message);
	publisher_status added = publisher_workspace_select(workspace,
		"local.bin", publisher_version_info(version)->version, nullptr,
		nullptr, nullptr, &error);
	publisher_version_free(&version);
	publisher_workspace_close(&workspace);
	require(added == PUBLISHER_OK, error.message);
	sqlite3 *database = nullptr;
	int opened = sqlite3_open((root / ".publisher" / "state.sqlite3")
		.u8string().c_str(), &database);
	if (opened != SQLITE_OK) {
		std::string message = sqlite3_errmsg(database);
		sqlite3_close(database);
		throw std::runtime_error(message);
	}
	/* Keep baseline advancement observable after the manifest is visible.
	 * A bounded query delays only this fixture and adds no production hook.
	 */
	const char *trigger = "CREATE TRIGGER slow_baseline BEFORE INSERT "
		"ON baseline BEGIN SELECT sum(i) FROM (WITH RECURSIVE "
		"delay(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM delay "
		"WHERE i<4000000) SELECT i FROM delay); END";
	int prepared = sqlite3_exec(database, trigger, nullptr, nullptr,
		nullptr);
	std::string preparation_error = sqlite3_errmsg(database);
	sqlite3_close(database);
	require(prepared == SQLITE_OK, preparation_error);
	fs::path output = temporary.path / "stdout";
	fs::path diagnostic = temporary.path / "stderr";
	Child child({cli, "--workspace", root.u8string(), "--json",
		"--progress", "never", "commit", "late001"},
		output, diagnostic);
	fs::path manifest = root / "releases" / "snapshots" / "late001.bin";
	auto deadline = std::chrono::steady_clock::now() + 5s;
	while (!fs::exists(manifest) &&
	       std::chrono::steady_clock::now() < deadline)
		std::this_thread::sleep_for(2ms);
	require(fs::exists(manifest), "Commit did not publish its manifest: " +
		publisher_test::read(diagnostic));
	require(!child.wait(0ms),
		"Commit fixture finished before the publication "
		"signal boundary");
	child.interrupt();
	require(child.wait(20s), "Commit did not finish after late SIGINT");
	require(child.exit_code == 0,
		"Late SIGINT changed a committed commit's result: " +
		publisher_test::read(diagnostic));
	publisher_release *release = nullptr;
	publisher_buffer *json = nullptr;
	require(publisher_read_release((root / "releases").u8string().c_str(),
		"late001", nullptr, nullptr, &release, &error) == PUBLISHER_OK,
		error.message);
	require(publisher_release_encode(publisher_release_info_get(release),
		&json, &error) == PUBLISHER_OK, error.message);
	const std::string expected((const char *)publisher_buffer_data(json),
		publisher_buffer_size(json));
	publisher_buffer_free(&json);
	publisher_release_free(&release);
	require(publisher_test::read(output) == expected,
		"Late SIGINT suppressed the successful release result");
	require(publisher_test::read(diagnostic).empty(),
		"Successful commit emitted a cancellation diagnostic");
	require(publisher_workspace_open(root.u8string().c_str(), &workspace,
		&error) == PUBLISHER_OK, error.message);
	publisher_changes *changes = nullptr;
	publisher_status checked = publisher_workspace_status(workspace,
		nullptr, nullptr, &changes, &error);
	size_t remaining = publisher_changes_count(changes);
	publisher_changes_free(&changes);
	publisher_workspace_close(&workspace);
	require(checked == PUBLISHER_OK, error.message);
	require(remaining == 0,
		"Late SIGINT left committed release changes outside "
		"the baseline");
}

static int run(int argc, const std::string &cli)
{
	try {
		require(argc == 2, "Usage: cli_interrupt PUBLISHER_CLI");
		interrupt_init(cli, true, false);
		interrupt_init(cli, false, false);
		interrupt_init(cli, false, true);
		interrupt_init(cli, true, true);
		interrupt_direct_add(cli);
		interrupt_after_publication(cli);
		return 0;
	} catch (const std::exception &error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
{
	try {
		return run(argc, argc > 1 ? utf8(argv[1]) : "");
	} catch (const std::exception &error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
#else
int main(int argc, char **argv)
{
	return run(argc, argc > 1 ? argv[1] : "");
}
#endif
