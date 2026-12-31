#ifndef PUBLISHER_TEST_SUPPORT_HPP
#define PUBLISHER_TEST_SUPPORT_HPP

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace publisher_test {

namespace fs = std::filesystem;

inline void write(const fs::path &path, const std::string &data)
{
	fs::create_directories(path.parent_path());
	std::ofstream stream(path, std::ios::binary);
	stream.write(data.data(), static_cast<std::streamsize>(data.size()));
	if (!stream)
		throw std::runtime_error("Cannot write fixture " +
			path.string());
}

inline std::string read(const fs::path &path)
{
	std::ifstream stream(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(stream), {});
}

inline std::string gzip(const std::string &data)
{
	const char header[] = {31, (char)139, 8, 0, 0, 0, 0, 0, 0, (char)255};
	std::string output(header, sizeof(header));
	size_t offset = 0;
	do {
		size_t size = data.size() - offset;
		if (size > 65535)
			size = 65535;
		bool final = offset + size == data.size();
		output.push_back(final ? 1 : 0);
		uint16_t length = static_cast<uint16_t>(size);
		uint16_t inverse = static_cast<uint16_t>(~length);
		output.push_back(static_cast<char>(length));
		output.push_back(static_cast<char>(length >> 8));
		output.push_back(static_cast<char>(inverse));
		output.push_back(static_cast<char>(inverse >> 8));
		output.append(data, offset, size);
		offset += size;
		if (final)
			break;
	} while (true);
	uint32_t checksum = 0xffffffffu;
	for (unsigned char byte : data) {
		checksum ^= byte;
		for (int bit = 0; bit < 8; ++bit)
			checksum = (checksum >> 1) ^
				(0xedb88320u & (0u - (checksum & 1u)));
	}
	checksum = ~checksum;
	uint32_t size = static_cast<uint32_t>(data.size());
	for (int i = 0; i < 4; ++i)
		output.push_back(static_cast<char>(checksum >> (i * 8)));
	for (int i = 0; i < 4; ++i)
		output.push_back(static_cast<char>(size >> (i * 8)));
	return output;
}

struct TemporaryDirectory {
	fs::path path;

	TemporaryDirectory()
	{
		static std::atomic<unsigned> sequence{0};
		auto stamp = std::chrono::steady_clock::now()
			.time_since_epoch().count();
		/* Windows TEMP can contain a short name such as RUNNER~1. */
		path = fs::canonical(fs::temp_directory_path()) /
			("publisher-test-" + std::to_string(stamp) + "-" +
				std::to_string(sequence++));
		fs::create_directories(path);
	}

	~TemporaryDirectory()
	{
		std::error_code ignored;
		fs::remove_all(path, ignored);
	}
};

class HttpServer {
public:
	explicit HttpServer(const fs::path &root, size_t workers = 1)
		: root_(root), clients_(workers, invalid_socket)
	{
#ifdef _WIN32
		WSADATA data;
		if (WSAStartup(MAKEWORD(2, 2), &data))
			throw std::runtime_error("WSAStartup failed");
#endif
		socket_ = socket(AF_INET, SOCK_STREAM, 0);
		if (socket_ == invalid_socket)
			throw std::runtime_error("Cannot create HTTP socket");
		sockaddr_in address{};
		address.sin_family = AF_INET;
		address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		address.sin_port = 0;
		if (bind(socket_, reinterpret_cast<sockaddr *>(&address),
		    sizeof(address)) || listen(socket_, 8)) {
			close_socket(socket_);
			throw std::runtime_error("Cannot bind HTTP socket");
		}
#ifdef _WIN32
		int length = sizeof(address);
#else
		socklen_t length = sizeof(address);
#endif
		if (getsockname(socket_, reinterpret_cast<sockaddr *>(&address),
		    &length)) {
			close_socket(socket_);
			throw std::runtime_error("Cannot inspect HTTP socket");
		}
		url = "http://127.0.0.1:" +
			std::to_string(ntohs(address.sin_port));
		for (size_t i = 0; i < workers; ++i)
			threads_.emplace_back([this, i] { serve(i); });
	}

	~HttpServer()
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			stopping_ = true;
			for (auto client : clients_)
				if (client != invalid_socket)
					shutdown(client, 2);
		}
		condition_.notify_all();
		shutdown(socket_, 2);
		close_socket(socket_);
		for (auto &thread : threads_)
			thread.join();
#ifdef _WIN32
		WSACleanup();
#endif
	}

	size_t requests(const std::string &path = "")
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!path.empty())
			return requests_[path];
		size_t count = 0;
		for (const auto &request : requests_)
			count += request.second;
		return count;
	}

	void respond(const std::string &path, int status,
		const std::string &body, const std::string &encoding = "",
		const std::string &headers = "",
		const std::string &required_request = "")
	{
		std::lock_guard<std::mutex> lock(mutex_);
		responses_[path] = {{status, body, encoding, headers,
			required_request}};
	}

	// Match several permitted request headers for a single path, without
	// depending on the timing of worker progress callbacks.
	void respond_variant(const std::string &path, int status,
		const std::string &body, const std::string &headers,
		const std::string &required_request)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		responses_[path].push_back({status, body, "", headers,
			required_request});
	}

	void redirect(const std::string &path, const std::string &location)
	{
		respond(path, 302, "", "", "Location: " + location + "\r\n");
	}

	void gate(const std::string &path, bool after_headers = false,
		std::chrono::milliseconds timeout = std::chrono::seconds(5))
	{
		std::lock_guard<std::mutex> lock(mutex_);
		gates_[path] = {after_headers, false, timeout};
	}

	void release(const std::string &path)
	{
		{
			std::lock_guard<std::mutex> lock(mutex_);
			auto found = gates_.find(path);
			if (found != gates_.end())
				found->second.released = true;
		}
		condition_.notify_all();
	}

	bool wait_for_request(const std::string &path,
		std::chrono::milliseconds timeout = std::chrono::seconds(5))
	{
		std::unique_lock<std::mutex> lock(mutex_);
		return condition_.wait_for(lock, timeout,
			[&] { return requests_[path] || stopping_; }) &&
			requests_[path];
	}

	bool wait_for_headers(const std::string &path,
		std::chrono::milliseconds timeout = std::chrono::seconds(5))
	{
		std::unique_lock<std::mutex> lock(mutex_);
		return condition_.wait_for(lock, timeout,
			[&] { return headers_[path] || stopping_; }) &&
			headers_[path];
	}

	std::string url;

private:
#ifdef _WIN32
	using socket_type = SOCKET;
	static constexpr socket_type invalid_socket = INVALID_SOCKET;
#else
	using socket_type = int;
	static constexpr socket_type invalid_socket = -1;
#endif
	fs::path root_;
	socket_type socket_ = invalid_socket;
	std::vector<socket_type> clients_;
	std::vector<std::thread> threads_;
	std::atomic<bool> stopping_{false};
	std::mutex mutex_;
	std::condition_variable condition_;
	std::map<std::string, size_t> requests_;
	std::map<std::string, size_t> headers_;
	struct Response {
		int status;
		std::string body;
		std::string encoding;
		std::string headers;
		std::string required_request;
	};
	std::map<std::string, std::vector<Response>> responses_;
	struct Gate {
		bool after_headers;
		bool released;
		std::chrono::milliseconds timeout;
	};
	std::map<std::string, Gate> gates_;

	static void close_socket(socket_type descriptor)
	{
#ifdef _WIN32
		closesocket(descriptor);
#else
		close(descriptor);
#endif
	}

	bool await_gate(const std::string &path, bool after_headers)
	{
		std::unique_lock<std::mutex> lock(mutex_);
		auto found = gates_.find(path);
		if (found != gates_.end() &&
		    found->second.after_headers == after_headers) {
			auto ready = [&] {
				return found->second.released || stopping_;
			};
			condition_.wait_for(lock, found->second.timeout, ready);
		}
		return !stopping_;
	}

	bool send_bytes(socket_type client, const std::string &bytes)
	{
		size_t sent = 0;
		while (sent < bytes.size() && !stopping_) {
			int remaining = static_cast<int>(bytes.size() - sent);
			int flags = 0;
#ifndef _WIN32
			flags = MSG_NOSIGNAL;
#endif
			int size = send(client, bytes.data() + sent,
				remaining, flags);
			if (size <= 0)
				return false;
			sent += static_cast<size_t>(size);
		}
		return !stopping_;
	}

	void finish_client(size_t worker, socket_type client)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		clients_[worker] = invalid_socket;
		close_socket(client);
	}

	Response response_for(const std::string &path,
		const std::string &request)
	{
		auto found = responses_.find(path);
		if (found == responses_.end())
			return {};
		for (const auto &variant : found->second) {
			if (variant.required_request.empty() ||
			    request.find(variant.required_request) !=
				    std::string::npos)
				return variant;
		}
		return {400, "unexpected request", "", "", ""};
	}

	void serve(size_t worker)
	{
		while (!stopping_) {
			socket_type client = accept(socket_, nullptr, nullptr);
			if (client == invalid_socket)
				return;
			{
				std::lock_guard<std::mutex> lock(mutex_);
				if (stopping_) {
					close_socket(client);
					return;
				}
				clients_[worker] = client;
			}
			std::string request;
			char buffer[4096];
			while (request.find("\r\n\r\n") == std::string::npos &&
			       request.size() < 16384) {
				int size = recv(client, buffer,
					sizeof(buffer), 0);
				if (size <= 0)
					break;
				request.append(buffer,
					static_cast<size_t>(size));
			}
			auto begin = request.find(' ');
			auto end = request.find(' ', begin + 1);
			std::string path = begin == std::string::npos ? "" :
				request.substr(begin + 1, end - begin - 1);
			Response result{};
			{
				std::lock_guard<std::mutex> lock(mutex_);
				++requests_[path];
				result = response_for(path, request);
			}
			condition_.notify_all();
			if (!await_gate(path, false)) {
				finish_client(worker, client);
				continue;
			}
			if (!result.status) {
				fs::path file = root_ /
					path.substr(path.empty() ? 0 : 1);
				std::error_code error;
				bool exists = !path.empty() &&
					path.find("..") == std::string::npos &&
					fs::is_regular_file(file, error);
				result.status = exists ? 200 : 404;
				result.body = exists ? read(file) : "missing";
			}
			std::string response = "HTTP/1.1 " +
				std::to_string(result.status) + " Fixture\r\n";
			if (!result.encoding.empty())
				response += "Content-Encoding: " +
					result.encoding + "\r\n";
			response += result.headers;
			response += "Connection: close\r\nContent-Length: ";
			response += std::to_string(result.body.size()) +
				"\r\n\r\n";
			if (send_bytes(client, response)) {
				{
					std::lock_guard<std::mutex> lock(
						mutex_);
					++headers_[path];
				}
				condition_.notify_all();
				if (await_gate(path, true))
					send_bytes(client, result.body);
			}
			finish_client(worker, client);
		}
	}
};

}

#endif
