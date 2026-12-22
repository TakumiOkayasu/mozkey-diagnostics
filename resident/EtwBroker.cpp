#include "EtwBroker.hpp"
#include "EtwBrokerProtocol.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace resident {
namespace {
namespace fs = std::filesystem;
using namespace etw_broker;
using namespace mozkey::trace;

constexpr DWORD kConnectTimeoutMs {15'000};
constexpr DWORD kTransferTimeoutMs {30'000};
constexpr DWORD kPipeClientRights {FILE_READ_DATA | FILE_WRITE_DATA | FILE_READ_ATTRIBUTES |
	FILE_WRITE_ATTRIBUTES | SYNCHRONIZE};
constexpr auto kPipeBufferSize {64u * 1024};
constexpr auto kFirstInstance {PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED};
constexpr auto kPipeMode {PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS};
using StartReply = std::array<std::uint32_t, 9>;
using StopReply = std::array<std::uint32_t, 5>;
using CopyReply = std::array<std::uint32_t, 3>;

struct CloseHandleDeleter {
	void operator()(HANDLE handle) const { CloseHandle(handle); }
};
using Handle = std::unique_ptr<void, CloseHandleDeleter>;

Handle OwnedHandle(HANDLE handle)
{
	return Handle {handle == INVALID_HANDLE_VALUE ? nullptr : handle};
}

struct LocalFreeDeleter {
	void operator()(void *value) const { LocalFree(value); }
};

struct CoTaskMemFreeDeleter {
	void operator()(void *value) const { CoTaskMemFree(value); }
};

class Security {
public:
	explicit Security(const wchar_t *sddl)
	{
		PSECURITY_DESCRIPTOR descriptor {};
		if (ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl, SDDL_REVISION_1, &descriptor, nullptr)) {
			descriptor_.reset(descriptor);
		}
	}
	SECURITY_ATTRIBUTES Attributes() const
	{
		return {sizeof(SECURITY_ATTRIBUTES), descriptor_.get(), FALSE};
	}
private:
	std::unique_ptr<void, LocalFreeDeleter> descriptor_;
};

std::wstring NewId()
{
	GUID id {};
	std::array<wchar_t, 39> text {};
	if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, text.data(), static_cast<int>(text.size()))) {
		return {};
	}
	std::wstring result {text.data()};
	std::erase_if(result, [](wchar_t ch) { return ch == L'{' || ch == L'}' || ch == L'-'; });
	std::ranges::transform(result, result.begin(), [](wchar_t ch) -> wchar_t {
		return ch >= L'A' && ch <= L'F' ? ch + L'a' - L'A' : ch;
	});
	return result;
}

std::wstring PipeName(std::wstring_view nonce)
{
	return std::wstring {LR"(\\.\pipe\MozkeyDiagnostics-ETW-)"}.append(nonce);
}

std::wstring ProcessImage(HANDLE process)
{
	std::wstring image(32768, L'\0');
	DWORD size = static_cast<DWORD>(image.size());
	if (!QueryFullProcessImageNameW(process, 0, image.data(), &size)) {
		return {};
	}
	image.resize(size);
	return image;
}

Handle OpenImage(const wchar_t *path, DWORD access)
{
	return OwnedHandle(CreateFileW(path, access, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL, nullptr));
}

bool SameFile(HANDLE first, HANDLE second)
{
	FILE_ID_INFO first_id {}, second_id {};
	if (GetFileInformationByHandleEx(first, FileIdInfo, &first_id, sizeof(first_id)) &&
		GetFileInformationByHandleEx(second, FileIdInfo, &second_id, sizeof(second_id))) {
		return first_id.VolumeSerialNumber == second_id.VolumeSerialNumber &&
			std::ranges::equal(first_id.FileId.Identifier, second_id.FileId.Identifier);
	}
	BY_HANDLE_FILE_INFORMATION first_info {}, second_info {};
	return GetFileInformationByHandle(first, &first_info) && GetFileInformationByHandle(second, &second_info) &&
		(first_info.nFileIndexHigh != 0 || first_info.nFileIndexLow != 0) &&
		first_info.dwVolumeSerialNumber == second_info.dwVolumeSerialNumber &&
		first_info.nFileIndexHigh == second_info.nFileIndexHigh && first_info.nFileIndexLow == second_info.nFileIndexLow;
}

struct PinnedImage {
	fs::path path;
	Handle file;
	std::vector<Handle> parents;
};

DWORD PinImage(const std::wstring &image, PinnedImage &pinned)
{
	// Attribute-only access does not establish the read sharing restriction.
	pinned.file = OpenImage(image.c_str(), GENERIC_READ);
	if (!pinned.file) {
		return GetLastError();
	}
	std::wstring normalized(32768, L'\0');
	const auto length = GetFinalPathNameByHandleW(pinned.file.get(), normalized.data(),
		static_cast<DWORD>(normalized.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
	if (length == 0) {
		return GetLastError();
	}
	if (length >= normalized.size()) {
		return ERROR_FILENAME_EXCED_RANGE;
	}
	normalized.resize(length);
	constexpr std::wstring_view kExtendedPrefix {LR"(\\?\)"};
	constexpr std::wstring_view kUncPrefix {LR"(\\?\UNC\)"};
	std::size_t root_length {3};
	if (normalized.starts_with(kUncPrefix)) {
		normalized.replace(0, kUncPrefix.size(), LR"(\\)");
		const auto server_end = normalized.find(L'\\', 2);
		root_length = server_end == normalized.npos ? normalized.npos : normalized.find(L'\\', server_end + 1);
		if (root_length == normalized.npos) {
			return ERROR_PATH_NOT_FOUND;
		}
	} else {
		if (!normalized.starts_with(kExtendedPrefix)) {
			return ERROR_PATH_NOT_FOUND;
		}
		normalized.erase(0, kExtendedPrefix.size());
	}
	pinned.path = fs::path(normalized);
	if (!pinned.path.is_absolute()) {
		return ERROR_PATH_NOT_FOUND;
	}
	std::vector<fs::path> parents;
	for (auto path = pinned.path.parent_path(); path.native().size() >= root_length;) {
		parents.push_back(path);
		auto parent = path.parent_path();
		if (parent == path) {
			break;
		}
		path = std::move(parent);
	}
	// Hold the directories from the root down. Reopen the fully pinned name
	// and check it still identifies the file opened before normalization.
	for (auto directory = parents.rbegin(); directory != parents.rend(); ++directory) {
		auto handle = OwnedHandle(CreateFileW(directory->c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
			FILE_SHARE_READ, nullptr, OPEN_EXISTING,
			FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
		FILE_ATTRIBUTE_TAG_INFO info {};
		if (!handle || !GetFileInformationByHandleEx(handle.get(), FileAttributeTagInfo, &info, sizeof(info))) {
			return GetLastError();
		}
		if (!(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || IsReparseTagNameSurrogate(info.ReparseTag)) {
			return ERROR_ACCESS_DENIED;
		}
		pinned.parents.push_back(std::move(handle));
	}
	const auto verified = OpenImage(pinned.path.c_str(), GENERIC_READ);
	if (!verified) {
		return GetLastError();
	}
	return SameFile(pinned.file.get(), verified.get()) ? ERROR_SUCCESS : ERROR_ACCESS_DENIED;
}

Handle OpenToken(HANDLE process, DWORD access)
{
	HANDLE token {};
	return OpenProcessToken(process, access, &token) ? Handle {token} : Handle {};
}

// Credential elevation can use a different account. Enable this privilege only
// while opening query handles to the specific process chosen by the caller.
class ProcessQueryPrivilege {
public:
	ProcessQueryPrivilege() : token_ {OpenToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY)}
	{
		LUID debug {};
		if (token_ && LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &debug)) {
			TOKEN_PRIVILEGES enabled {1, {{debug, SE_PRIVILEGE_ENABLED}}};
			DWORD size {};
			restore_ = AdjustTokenPrivileges(token_.get(), FALSE, &enabled, sizeof(previous_), &previous_, &size)
				&& GetLastError() == ERROR_SUCCESS;
		}
	}
	~ProcessQueryPrivilege()
	{
		if (restore_) {
			AdjustTokenPrivileges(token_.get(), FALSE, &previous_, 0, nullptr, nullptr);
		}
	}
	ProcessQueryPrivilege(const ProcessQueryPrivilege &) = delete;
	ProcessQueryPrivilege &operator=(const ProcessQueryPrivilege &) = delete;
private:
	Handle token_;
	TOKEN_PRIVILEGES previous_ {};
	bool restore_ {};
};

std::vector<std::byte> TokenData(HANDLE token, TOKEN_INFORMATION_CLASS property)
{
	DWORD size {};
	if (GetTokenInformation(token, property, nullptr, 0, &size) || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
		return {};
	}
	std::vector<std::byte> data(size);
	if (!GetTokenInformation(token, property, data.data(), size, &size)) {
		return {};
	}
	return data;
}

std::wstring CallerLogonSid(HANDLE caller_token)
{
	const auto integrity = TokenData(caller_token, TokenIntegrityLevel);
	const auto logon = TokenData(caller_token, TokenLogonSid);
	if (integrity.empty() || logon.empty()) {
		return {};
	}
	const auto groups = reinterpret_cast<const TOKEN_GROUPS *>(logon.data());
	const auto label = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(integrity.data())->Label.Sid;
	const auto rid_count = *GetSidSubAuthorityCount(label);
	const auto rid = rid_count == 0 ? 0 : *GetSidSubAuthority(label, rid_count - 1u);
	if (groups->GroupCount != 1 || rid < SECURITY_MANDATORY_MEDIUM_RID || rid >= SECURITY_MANDATORY_HIGH_RID) {
		return {};
	}
	PWSTR text {};
	if (!ConvertSidToStringSidW(groups->Groups[0].Sid, &text)) {
		return {};
	}
	const std::unique_ptr<wchar_t, LocalFreeDeleter> sid {text};
	return sid.get();
}

DWORD WaitForIo(HANDLE pipe, OVERLAPPED &operation, HANDLE peer, DWORD timeout, DWORD &used)
{
	const HANDLE waits[] {operation.hEvent, peer};
	const auto wait = WaitForMultipleObjects(2, waits, FALSE, timeout);
	if (wait == WAIT_OBJECT_0) {
		return GetOverlappedResult(pipe, &operation, &used, FALSE) ? ERROR_SUCCESS : GetLastError();
	}
	const DWORD error = wait == WAIT_TIMEOUT ? ERROR_TIMEOUT : ERROR_BROKEN_PIPE;
	CancelIoEx(pipe, &operation);
	GetOverlappedResult(pipe, &operation, &used, TRUE);
	return error;
}

class Channel {
public:
	Channel(Handle pipe, HANDLE peer) : pipe_ {std::move(pipe)}, peer_ {peer} {}
	DWORD Connect()
	{
		const Handle ready {CreateEventW(nullptr, TRUE, FALSE, nullptr)};
		if (!ready) {
			return GetLastError();
		}
		OVERLAPPED operation {};
		operation.hEvent = ready.get();
		if (ConnectNamedPipe(pipe_.get(), &operation)) {
			return ERROR_SUCCESS;
		}
		const auto error = GetLastError();
		if (error == ERROR_PIPE_CONNECTED) {
			return ERROR_SUCCESS;
		}
		DWORD used {};
		return error == ERROR_IO_PENDING ? WaitForIo(pipe_.get(), operation, peer_, kConnectTimeoutMs, used) : error;
	}

	HANDLE HandleValue() const { return pipe_.get(); }
	bool PeerRunning() const { return WaitForSingleObject(peer_, 0) == WAIT_TIMEOUT; }

	template<typename Element, std::size_t N>
	DWORD Read(std::array<Element, N> &value, DWORD timeout = kTransferTimeoutMs)
	{
		return Receive(std::as_writable_bytes(std::span {value}), timeout);
	}

	template<typename Element, std::size_t N>
	DWORD Write(const std::array<Element, N> &value)
	{
		return Send(std::as_bytes(std::span {value}));
	}

	DWORD Receive(std::span<std::byte> bytes, DWORD timeout = kTransferTimeoutMs)
	{
		return Transfer(ReadFile, bytes.data(), static_cast<DWORD>(bytes.size()), timeout);
	}

	DWORD Send(std::span<const std::byte> bytes, DWORD timeout = kTransferTimeoutMs)
	{
		return Transfer(WriteFile, bytes.data(), static_cast<DWORD>(bytes.size()), timeout);
	}

private:
	template<typename TransferFile, typename Buffer>
	DWORD Transfer(TransferFile transfer, Buffer buffer, DWORD size, DWORD timeout)
	{
		const Handle ready {CreateEventW(nullptr, TRUE, FALSE, nullptr)};
		if (!ready) {
			return GetLastError();
		}
		OVERLAPPED operation {};
		operation.hEvent = ready.get();
		DWORD used {};
		if (!transfer(pipe_.get(), buffer, size, &used, &operation)) {
			auto error = GetLastError();
			if (error != ERROR_IO_PENDING) {
				return error;
			}
			error = WaitForIo(pipe_.get(), operation, peer_, timeout, used);
			if (error != ERROR_SUCCESS) {
				return error;
			}
		}
		return used == size ? ERROR_SUCCESS : ERROR_INVALID_DATA;
	}

	Handle pipe_;
	HANDLE peer_;
};

class Capture {
public:
	~Capture()
	{
		for (int retry = 0; handle_ && retry < 3; ++retry) {
			Stop();
			if (handle_) {
				Sleep(100);
			}
		}
		if (!handle_) {
			RemoveStaging();
		}
	}

	CaptureState State() const
	{
		if (handle_) {
			return CaptureState::kActive;
		}
		return stopped_ ? CaptureState::kStopped : CaptureState::kEmpty;
	}

	TraceStartResult Start()
	{
		if (const auto status = RemoveStaging(); status != ERROR_SUCCESS) {
			return {.start_status = status};
		}
		const auto id = NewId();
		PWSTR programs {};
		if (id.empty() || FAILED(SHGetKnownFolderPath(FOLDERID_ProgramFiles, 0, nullptr, &programs))) {
			return {.start_status = ERROR_PATH_NOT_FOUND};
		}
		const std::unique_ptr<wchar_t, CoTaskMemFreeDeleter> root {programs};
		const auto root_attributes = GetFileAttributesW(root.get());
		if (root_attributes == INVALID_FILE_ATTRIBUTES) {
			return {.start_status = GetLastError()};
		}
		if ((root_attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
			return {.start_status = ERROR_ACCESS_DENIED};
		}
		const auto directory = fs::path(root.get()) / (L"MozkeyDiagnostics-ETW-" + id);
		const Security security {L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)"};
		auto attributes = security.Attributes();
		if (!attributes.lpSecurityDescriptor || !CreateDirectoryW(directory.c_str(), &attributes)) {
			return {.start_status = GetLastError()};
		}
		directory_ = directory;
		trace_ = directory_ / L"events.etl";
		auto result = StartTraceSession(L"Mozkey472-" + id, trace_);
		handle_ = result.handle;
		if (!handle_) {
			RemoveStaging();
		}
		return result;
	}

	TraceControlResult Stop()
	{
		if (handle_) {
			const auto result = StopTraceSession(handle_);
			if (result.Stopped()) {
				handle_ = {};
				stopped_ = result;
			}
			return result;
		}
		return stopped_.value_or(TraceControlResult {.status = ERROR_INVALID_STATE});
	}

	DWORD Copy(Channel &channel) const
	{
		const auto file = OwnedHandle(CreateFileW(trace_.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
			FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
		LARGE_INTEGER size {};
		if (!file || !GetFileSizeEx(file.get(), &size)) {
			return channel.Write(CopyReply {kVersion, GetLastError(), 0});
		}
		if (!ValidTraceSize(static_cast<std::uint64_t>(size.QuadPart))) {
			return channel.Write(CopyReply {kVersion, ERROR_INVALID_DATA, 0});
		}
		const auto bytes = static_cast<std::uint32_t>(size.QuadPart);
		const auto deadline = GetTickCount64() + kTransferTimeoutMs;
		if (const auto status = channel.Write(CopyReply {kVersion, ERROR_SUCCESS, bytes}); status != ERROR_SUCCESS) {
			return status;
		}
		std::array<std::byte, kPipeBufferSize> buffer {};
		for (auto remaining = bytes; remaining > 0;) {
			const auto amount = std::min(remaining, kPipeBufferSize);
			DWORD read {};
			if (!ReadFile(file.get(), buffer.data(), amount, &read, nullptr) || read != amount) {
				return ERROR_READ_FAULT;
			}
			const auto timeout = static_cast<DWORD>(RemainingMilliseconds(GetTickCount64(), deadline));
			if (timeout == 0) {
				return ERROR_TIMEOUT;
			}
			if (const auto status = channel.Send(std::span {buffer}.first(amount), timeout); status != ERROR_SUCCESS) {
				return status;
			}
			remaining -= amount;
		}
		return ERROR_SUCCESS;
	}

private:
	DWORD RemoveStaging()
	{
		if (!trace_.empty() && !DeleteFileW(trace_.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND) {
			return GetLastError();
		}
		if (!directory_.empty() && !RemoveDirectoryW(directory_.c_str()) && GetLastError() != ERROR_PATH_NOT_FOUND) {
			return GetLastError();
		}
		trace_.clear();
		directory_.clear();
		stopped_.reset();
		return ERROR_SUCCESS;
	}

	fs::path directory_;
	fs::path trace_;
	TraceSessionHandle handle_ {};
	std::optional<TraceControlResult> stopped_;
};

DWORD Serve(Channel &channel)
{
	Capture capture;
	while (true) {
		std::array<std::uint32_t, 2> message {};
		const auto received = channel.Read(message, INFINITE);
		if (received != ERROR_SUCCESS) {
			return received;
		}
		if (!channel.PeerRunning()) {
			return ERROR_BROKEN_PIPE;
		}
		const auto request = ParseRequest(message);
		if (!request) {
			return ERROR_INVALID_DATA;
		}
		const DWORD allowed = Allows(capture.State(), *request) ? ERROR_SUCCESS : ERROR_INVALID_STATE;
		DWORD status {};
		switch (*request) {
		case Request::kStart: {
			const auto trace = allowed == ERROR_SUCCESS ? capture.Start() : TraceStartResult {};
			status = channel.Write(StartReply {kVersion, allowed, trace.start_status, trace.mozkey_enable,
				trace.windows_tsf_enable, trace.windows_tsf_ui_enable, trace.rollback_status.has_value(),
				trace.rollback_status.value_or(0), trace.handle != 0});
			break;
		}
		case Request::kStop: {
			const auto trace = allowed == ERROR_SUCCESS ? capture.Stop() : TraceControlResult {};
			status = channel.Write(StopReply {kVersion, allowed, trace.status, trace.events_lost, trace.log_buffers_lost});
			break;
		}
		case Request::kCopy:
			status = allowed == ERROR_SUCCESS ? capture.Copy(channel) : channel.Write(CopyReply {kVersion, allowed, 0});
			break;
		}
		if (status != ERROR_SUCCESS) {
			return status;
		}
	}
}
} // namespace

struct EtwBroker::Connection {
	Connection(Handle process, Handle pipe) : process {std::move(process)}, channel {std::move(pipe), this->process.get()} {}

	template<std::size_t N>
	DWORD RequestReply(Request request, std::array<std::uint32_t, N> &reply)
	{
		if (const auto status = channel.Write(std::array {kVersion, static_cast<std::uint32_t>(request)});
			status != ERROR_SUCCESS) {
			return status;
		}
		if (const auto status = channel.Read(reply); status != ERROR_SUCCESS) {
			return status;
		}
		return reply[0] == kVersion ? ERROR_SUCCESS : ERROR_INVALID_DATA;
	}

	Handle process;
	Channel channel;
};

EtwBroker::EtwBroker(std::unique_ptr<Connection> connection) : connection_ {std::move(connection)} {}
EtwBroker::~EtwBroker() = default;

std::uint32_t EtwBroker::Launch(std::unique_ptr<EtwBroker> &broker)
{
	if (broker) {
		return ERROR_INVALID_STATE;
	}
	const auto image = ProcessImage(GetCurrentProcess());
	const auto nonce = NewId();
	std::array<wchar_t, MAX_PATH> system {};
	const auto length = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
	if (image.empty() || nonce.empty() || length == 0 || length >= system.size()) {
		return ERROR_PATH_NOT_FOUND;
	}
	PinnedImage pin;
	if (const auto status = PinImage(image, pin); status != ERROR_SUCCESS) {
		return status;
	}
	const auto parameters = L"--etw-worker " + std::to_wstring(GetCurrentProcessId()) + L" " + nonce;
	SHELLEXECUTEINFOW execute {sizeof(execute)};
	execute.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
	execute.lpVerb = L"runas";
	execute.lpFile = pin.path.c_str();
	execute.lpParameters = parameters.c_str();
	execute.lpDirectory = system.data();
	execute.nShow = SW_HIDE;
	const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	if (FAILED(apartment) && apartment != RPC_E_CHANGED_MODE) {
		return ERROR_GEN_FAILURE;
	}
	const auto launch_status = ShellExecuteExW(&execute) ? ERROR_SUCCESS : GetLastError();
	if (SUCCEEDED(apartment)) {
		CoUninitialize();
	}
	if (launch_status != ERROR_SUCCESS) {
		return launch_status;
	}
	Handle process {execute.hProcess};
	if (!process) {
		return ERROR_INVALID_HANDLE;
	}
	const auto deadline = GetTickCount64() + kConnectTimeoutMs;
	const auto name = PipeName(nonce);
	Handle pipe;
	while (!pipe && GetTickCount64() < deadline) {
		if (WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) {
			DWORD exit {};
			if (GetExitCodeProcess(process.get(), &exit) && exit != ERROR_SUCCESS) {
				return exit;
			}
			return ERROR_BROKEN_PIPE;
		}
		pipe = OwnedHandle(CreateFileW(name.c_str(), kPipeClientRights, 0, nullptr, OPEN_EXISTING,
			FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
		if (!pipe) {
			const auto error = GetLastError();
			if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) {
				return error;
			}
			Sleep(25);
		}
	}
	if (!pipe) {
		return ERROR_TIMEOUT;
	}
	ULONG server {};
	DWORD mode {PIPE_READMODE_MESSAGE};
	if (!GetNamedPipeServerProcessId(pipe.get(), &server) || server != GetProcessId(process.get()) ||
		!SetNamedPipeHandleState(pipe.get(), &mode, nullptr, nullptr)) {
		return ERROR_ACCESS_DENIED;
	}
	auto connection = std::make_unique<Connection>(std::move(process), std::move(pipe));
	std::array<std::uint32_t, 2> hello {};
	if (const auto status = connection->channel.Read(hello, kConnectTimeoutMs); status != ERROR_SUCCESS) {
		return status;
	}
	if (hello[0] != kVersion || hello[1] != ERROR_SUCCESS) {
		return ERROR_INVALID_DATA;
	}
	broker.reset(new EtwBroker(std::move(connection)));
	return ERROR_SUCCESS;
}

BrokerStartResult EtwBroker::Start()
{
	StartReply reply {};
	if (!connection_) {
		return {.transport_status = ERROR_BROKEN_PIPE};
	}
	const auto status = connection_->RequestReply(Request::kStart, reply);
	if (status != ERROR_SUCCESS || reply[6] > 1 || reply[8] > 1) {
		connection_.reset();
		return {.transport_status = status == ERROR_SUCCESS ? ERROR_INVALID_DATA : status};
	}
	return {
		.transport_status = reply[1],
		.trace = {reply[2], reply[3], reply[4], reply[5], reply[6] ? std::optional {reply[7]} : std::nullopt, 0},
		.stop_required = reply[8] != 0,
	};
}

BrokerStopResult EtwBroker::Stop()
{
	StopReply reply {};
	if (!connection_) {
		return {.transport_status = ERROR_BROKEN_PIPE};
	}
	if (const auto status = connection_->RequestReply(Request::kStop, reply); status != ERROR_SUCCESS) {
		connection_.reset();
		return {.transport_status = status};
	}
	return {.transport_status = reply[1], .trace = {reply[2], reply[3], reply[4]}};
}

std::uint32_t EtwBroker::CopyTrace(const fs::path &destination)
{
	if (!connection_) {
		return ERROR_BROKEN_PIPE;
	}
	auto file = OwnedHandle(CreateFileW(destination.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
		FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
	if (!file) {
		return GetLastError();
	}
	CopyReply reply {};
	auto status = connection_->RequestReply(Request::kCopy, reply);
	if (status != ERROR_SUCCESS || (reply[1] == ERROR_SUCCESS && !ValidTraceSize(reply[2]))) {
		connection_.reset();
		status = status == ERROR_SUCCESS ? ERROR_INVALID_DATA : status;
	} else {
		status = reply[1];
		const auto deadline = GetTickCount64() + kTransferTimeoutMs;
		std::array<std::byte, kPipeBufferSize> buffer {};
		for (auto remaining = status == ERROR_SUCCESS ? reply[2] : 0; remaining > 0;) {
			const auto amount = std::min(remaining, kPipeBufferSize);
			const auto timeout = static_cast<DWORD>(RemainingMilliseconds(GetTickCount64(), deadline));
			const auto received = timeout ? connection_->channel.Receive(std::span {buffer}.first(amount), timeout) : ERROR_TIMEOUT;
			if (received != ERROR_SUCCESS) {
				connection_.reset();
				status = received;
				break;
			}
			DWORD written {};
			if (status == ERROR_SUCCESS && (!WriteFile(file.get(), buffer.data(), amount, &written, nullptr) || written != amount)) {
				status = ERROR_WRITE_FAULT;
			}
			remaining -= amount;
		}
	}
	if (status != ERROR_SUCCESS) {
		FILE_DISPOSITION_INFO disposition {TRUE};
		SetFileInformationByHandle(file.get(), FileDispositionInfo, &disposition, sizeof(disposition));
	}
	return status;
}

int RunEtwBroker(std::wstring_view caller_pid, std::wstring_view nonce)
{
	const auto pid = ParseCallerPid(caller_pid);
	if (!pid || !IsNonce(nonce)) {
		return ERROR_INVALID_PARAMETER;
	}
	const auto worker_token = OpenToken(GetCurrentProcess(), TOKEN_QUERY);
	TOKEN_ELEVATION elevation {};
	DWORD size {};
	if (!worker_token || !GetTokenInformation(worker_token.get(), TokenElevation, &elevation, sizeof(elevation), &size) ||
		!elevation.TokenIsElevated) {
		return ERROR_ELEVATION_REQUIRED;
	}
	Handle caller {OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, *pid)};
	Handle caller_token = caller ? OpenToken(caller.get(), TOKEN_QUERY) : Handle {};
	if (!caller_token) {
		const ProcessQueryPrivilege privilege;
		caller.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, *pid));
		caller_token = caller ? OpenToken(caller.get(), TOKEN_QUERY) : Handle {};
	}
	if (!caller_token) {
		return ERROR_ACCESS_DENIED;
	}
	const auto logon_sid = CallerLogonSid(caller_token.get());
	const auto caller_image = ProcessImage(caller.get());
	const auto worker_image = ProcessImage(GetCurrentProcess());
	DWORD caller_session {}, worker_session {};
	if (logon_sid.empty() || caller_image.empty() || worker_image.empty() ||
		!ProcessIdToSessionId(*pid, &caller_session) || !ProcessIdToSessionId(GetCurrentProcessId(), &worker_session) ||
		caller_session != worker_session || WaitForSingleObject(caller.get(), 0) != WAIT_TIMEOUT) {
		return ERROR_ACCESS_DENIED;
	}
	const auto caller_file = OpenImage(caller_image.c_str(), FILE_READ_ATTRIBUTES);
	const auto worker_file = OpenImage(worker_image.c_str(), FILE_READ_ATTRIBUTES);
	if (!caller_file || !worker_file || !SameFile(caller_file.get(), worker_file.get())) {
		return ERROR_ACCESS_DENIED;
	}
	// Use individual data and attribute rights, not FILE_GENERIC_WRITE, which
	// includes the right to create another server instance of this pipe.
	static_assert(kPipeClientRights == 0x00100183);
	const auto sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x00100183;;;" + logon_sid + L")S:(ML;;NW;;;ME)";
	const Security security {sddl.c_str()};
	auto attributes = security.Attributes();
	if (!attributes.lpSecurityDescriptor) {
		return static_cast<int>(GetLastError());
	}
	const auto name = PipeName(nonce);
	auto pipe = OwnedHandle(CreateNamedPipeW(name.c_str(), kFirstInstance, kPipeMode, 1,
		kPipeBufferSize, kPipeBufferSize, kConnectTimeoutMs, &attributes));
	if (!pipe) {
		return static_cast<int>(GetLastError());
	}
	Channel channel {std::move(pipe), caller.get()};
	if (const auto status = channel.Connect(); status != ERROR_SUCCESS) {
		return static_cast<int>(status);
	}
	ULONG client {}, session {};
	if (!GetNamedPipeClientProcessId(channel.HandleValue(), &client) || client != *pid ||
		!GetNamedPipeClientSessionId(channel.HandleValue(), &session) || session != caller_session ||
		WaitForSingleObject(caller.get(), 0) != WAIT_TIMEOUT) {
		return ERROR_ACCESS_DENIED;
	}
	if (const auto status = channel.Write(std::array {kVersion, static_cast<std::uint32_t>(ERROR_SUCCESS)});
		status != ERROR_SUCCESS) {
		return static_cast<int>(status);
	}
	const auto status = Serve(channel);
	return status == ERROR_BROKEN_PIPE ? ERROR_SUCCESS : static_cast<int>(status);
}

} // namespace resident
