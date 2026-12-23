#include "Archive.hpp"

#include <algorithm>
#include <fstream>
#include <memory>
#include <random>
#include <regex>
#include <set>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include <zip.h>

namespace mozkey::archive {
namespace {

namespace fs = std::filesystem;
using Archive = std::unique_ptr<zip_t, decltype(&zip_discard)>;
using Member = std::unique_ptr<zip_file_t, decltype(&zip_fclose)>;
constexpr std::size_t maxBytes = 64 * 1024 * 1024;
constexpr std::size_t maxEntries = 1024;

void Require(bool valid)
{
	if (!valid) {
		throw std::runtime_error("Invalid or incomplete diagnostics archive");
	}
}

struct Format {
	const char* password {};
	bool envelope {};
};

std::size_t CheckedSize(const fs::path& path)
{
	Require(fs::is_regular_file(fs::symlink_status(path)));
#ifdef _WIN32
	const auto attributes = ::GetFileAttributesW(path.c_str());
	Require(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0);
#endif
	const auto bytes = fs::file_size(path);
	Require(bytes > 0 && bytes <= maxBytes);
	return static_cast<std::size_t>(bytes);
}

Archive Open(const fs::path& path, int mode)
{
	const auto utf8 = path.u8string();
	Archive archive {zip_open(reinterpret_cast<const char*>(utf8.c_str()), mode, nullptr), zip_discard};
	Require(archive != nullptr);
	return archive;
}

bool Shareable(const std::string& name)
{
	static const std::regex allowed {
		R"((capture|report)\.json|(?:trial-[1-9][0-9]{0,3}/)?(timeline|win32|events)\.csv|)"
		R"((complete|decoder|etw-starting|etw-start|etw-stop)\.txt|stop\.request|)"
		R"((marks|snapshot)-[0-9]{8}-[0-9]{9}-[a-zA-Z0-9][a-zA-Z0-9-]{0,31}-[a-f0-9]{8}\.json)"
	};
	return name.size() <= 96 && std::regex_match(name, allowed);
}

// Bound both incoming ZIPs and the bundle we are about to create.
class Limits {
public:
	void Accept(std::string name, zip_uint64_t size, bool envelope)
	{
		Require(size <= remaining);
		Require(envelope ? name == "diagnostics.zip" : Shareable(name));
		if (name == "report.json" || name == "capture.json") {
			Require(size <= 2 * 1024 * 1024);
		}
		if (name.ends_with("timeline.csv")) {
			Require(size <= 32 * 1024 * 1024);
		}
		// The allowlist only admits ASCII. Reject Windows aliases on all platforms.
		for (char& c : name) {
			if (c >= 'A' && c <= 'Z') {
				c = static_cast<char>(c - 'A' + 'a');
			}
		}
		Require(names.insert(name).second);
		remaining -= size;
	}

private:
	zip_uint64_t remaining {maxBytes};
	std::set<std::string> names;
};

// Check both declared and actual size before accepting a member. Never extract paths.
std::string Contents(zip_t* archive, zip_uint64_t index, std::size_t size, const char* password)
{
	Member member {zip_fopen_index_encrypted(archive, index, 0, password), zip_fclose};
	Require(member != nullptr);
	std::string data(size, '\0');
	std::size_t offset {};
	while (offset < size) {
		const auto count = zip_fread(member.get(), data.data() + offset, size - offset);
		Require(count > 0);
		offset += static_cast<std::size_t>(count);
	}
	char end {};
	Require(zip_fread(member.get(), &end, 1) == 0);
	Require(zip_fclose(member.release()) == 0);
	return data;
}

class Staging {
public:
	explicit Staging(const fs::path& parent)
		: folder {parent / ("mozkey-pending-" + std::to_string(std::random_device {}()))}
	{
		Require(fs::create_directory(folder));
	}

	~Staging()
	{
		std::error_code error;
		fs::remove(folder / "pending.zip", error);
		fs::remove(folder, error);
	}

	const fs::path folder;
};

Entries ReadEntries(const fs::path& path, Format format)
{
	CheckedSize(path);
	const auto archive = Open(path, ZIP_RDONLY | ZIP_CHECKCONS);
	const auto count = zip_get_num_entries(archive.get(), 0);
	Require(count > 0 && count <= static_cast<zip_int64_t>(maxEntries));
	Limits limits;
	Entries result;
	for (zip_uint64_t i = 0; i < static_cast<zip_uint64_t>(count); ++i) {
		zip_stat_t stat {};
		constexpr auto required = ZIP_STAT_NAME | ZIP_STAT_SIZE | ZIP_STAT_ENCRYPTION_METHOD;
		Require(zip_stat_index(archive.get(), i, 0, &stat) == 0 && (stat.valid & required) == required);
		Require(stat.encryption_method == (format.password ? ZIP_EM_AES_256 : ZIP_EM_NONE));
		const std::string name {stat.name};
		limits.Accept(name, stat.size, format.envelope);
		const auto size = static_cast<std::size_t>(stat.size);
		result.push_back({name, Contents(archive.get(), i, size, format.password)});
	}
	return result;
}

int Cancelled(zip_t*, void* context)
{
	return static_cast<std::stop_token*>(context)->stop_requested() ? 1 : 0;
}

void Write(const fs::path& destination, std::span<const Entry> entries, Format format, std::stop_token stop)
{
	Require(!stop.stop_requested());
	Require(!entries.empty() && entries.size() <= maxEntries);
	const Staging staging {destination.parent_path()};
	const auto pending = staging.folder / "pending.zip";
	auto archive = Open(pending, ZIP_CREATE | ZIP_EXCL);
	Require(zip_register_cancel_callback_with_state(archive.get(), Cancelled, nullptr, &stop) == 0);
	Limits limits;
	for (const auto& entry : entries) {
		limits.Accept(entry.name, entry.data.size(), format.envelope);
		auto* source = zip_source_buffer(archive.get(), entry.data.data(), entry.data.size(), 0);
		Require(source != nullptr);
		const auto index = zip_file_add(archive.get(), entry.name.c_str(), source, ZIP_FL_ENC_UTF_8);
		if (index < 0) {
			zip_source_free(source);
			throw std::runtime_error("Cannot add diagnostics entry");
		}
		if (format.password) {
			Require(zip_file_set_encryption(archive.get(), static_cast<zip_uint64_t>(index),
				ZIP_EM_AES_256, format.password) == 0);
		}
	}
	Require(zip_close(archive.get()) == 0);
	archive.release();
	// Compare each name and every byte, including the original ZIP in an envelope.
	Require(std::ranges::equal(ReadEntries(pending, format), entries));
	Require(!stop.stop_requested());
	// No replacement, even if another save completed during verification.
#ifdef _WIN32
	Require(::MoveFileW(pending.c_str(), destination.c_str()) != FALSE);
#else
	fs::create_hard_link(pending, destination);
#endif
}

const char* CheckedPassword(const std::string& password)
{
	Require(password.find('\0') == std::string::npos);
	const auto characters = std::ranges::count_if(password, [](unsigned char c) {
		return (c & 0xc0) != 0x80;
	});
	Require(characters >= 12);
	return password.c_str();
}

} // namespace

Entries Read(const fs::path& path)
{
	return ReadEntries(path, {});
}

void Save(const fs::path& destination, std::span<const Entry> entries, std::stop_token stop)
{
	Write(destination, entries, {}, stop);
}

void SaveEncrypted(const fs::path& destination, std::span<const Entry> entries,
	const std::string& password, std::stop_token stop)
{
	Write(destination, entries, {.password = CheckedPassword(password)}, stop);
}

void Protect(const fs::path& source, const std::string& password, std::stop_token stop)
{
	const Format format {.password = CheckedPassword(password), .envelope = true};
	Require(!stop.stop_requested() && source.filename() == "diagnostics.zip");
	const auto size = CheckedSize(source);
	Require(fs::hard_link_count(source) == 1);
	std::ifstream input {source, std::ios::binary};
	std::string original(size, '\0');
	Require(input.read(original.data(), static_cast<std::streamsize>(size)).good());
	Require(input.peek() == std::char_traits<char>::eof() && !input.bad());
	const Entry entry {"diagnostics.zip", std::move(original)};
	Write(source.parent_path() / "diagnostics.encrypted.zip", {&entry, 1}, format, stop);
}

} // namespace mozkey::archive
