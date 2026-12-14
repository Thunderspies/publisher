#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
int wmain(int argc, wchar_t **argv)
#else
int main(int argc, char **argv)
#endif
{
	namespace fs = std::filesystem;
	std::ofstream output("launcher-game-output.next", std::ios::binary);
	auto write = [&output](const std::string &value) {
		output << value.size() << ':' << value << '\n';
	};
	write(fs::current_path().generic_u8string());
	for (int i = 1; i < argc; ++i) {
#ifdef _WIN32
		write(fs::path(argv[i]).u8string());
#else
		write(argv[i]);
#endif
	}
	output.close();
	if (!output)
		return 1;
	std::error_code error;
	fs::rename("launcher-game-output.next", "launcher-game-output", error);
	return error ? 1 : 0;
}
