#include "framework.h"
#include "Log.h"

#include <mferror.h>
#include <cstdarg>
#include <cwchar>

namespace
{
	SRWLOCK g_logLock = SRWLOCK_INIT;
	std::wstring g_logPath;
	constexpr ULONGLONG kMaxLogBytes = 1024 * 1024;

	std::string ToUtf8(const wchar_t* text)
	{
		std::string result;
		const int needed = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
		if (needed <= 1)
		{
			return result;
		}
		result.resize(static_cast<size_t>(needed));
		if (WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), needed, nullptr, nullptr) == 0)
		{
			result.clear();
			return result;
		}
		result.resize(static_cast<size_t>(needed) - 1);
		return result;
	}

	const wchar_t* HintFor(HRESULT hr)
	{
		switch (hr)
		{
		case E_ACCESSDENIED:
			return L"Windows may be blocking access to the device. Check Settings > Privacy & security > "
				   L"Camera / Microphone and allow desktop apps to use them.";
		case MF_E_HW_MFT_FAILED_START_STREAMING:
		case MF_E_VIDEO_RECORDING_DEVICE_PREEMPTED:
		case MF_E_AUDIO_RECORDING_DEVICE_IN_USE:
		case MF_E_VIDEO_DEVICE_LOCKED:
		case HRESULT_FROM_WIN32(ERROR_SHARING_VIOLATION):
		case HRESULT_FROM_WIN32(ERROR_BUSY):
			return L"The device may be in use by another application.";
		case MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED:
		case MF_E_AUDIO_RECORDING_DEVICE_INVALIDATED:
		case HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED):
		case HRESULT_FROM_WIN32(ERROR_DEVICE_REMOVED):
		case HRESULT_FROM_WIN32(ERROR_GEN_FAILURE):
			return L"The device was disconnected or stopped responding.";
		case MF_E_NO_CAPTURE_DEVICES_AVAILABLE:
		case HRESULT_FROM_WIN32(ERROR_NOT_FOUND):
			return L"The device could not be found. Make sure it is connected.";
		case MF_E_TOPO_CODEC_NOT_FOUND:
		case MF_E_INVALIDMEDIATYPE:
		case MF_E_TOPO_UNSUPPORTED:
			return L"The selected format cannot be displayed. Choose a different encoder or resolution in "
				   L"Device > Settings.";
		default:
			return nullptr;
		}
	}
}

void Log::Initialize(const std::wstring& directory)
{
	AcquireSRWLockExclusive(&g_logLock);
	g_logPath.clear();
	if (!directory.empty())
	{
		g_logPath = directory + L"\\SpeedyVid.log";

		// Keep the log bounded: roll it over once it grows past the limit.
		WIN32_FILE_ATTRIBUTE_DATA data{};
		if (GetFileAttributesExW(g_logPath.c_str(), GetFileExInfoStandard, &data))
		{
			const ULONGLONG size = (static_cast<ULONGLONG>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
			if (size > kMaxLogBytes)
			{
				const std::wstring old = g_logPath + L".old";
				if (!MoveFileExW(g_logPath.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING) &&
					!DeleteFileW(g_logPath.c_str()))
				{
					OutputDebugStringW(L"SpeedyVid: unable to roll over log file\r\n");
				}
			}
		}
	}
	ReleaseSRWLockExclusive(&g_logLock);
}

void Log::Write(const wchar_t* format, ...)
{
	if (format == nullptr)
	{
		return;
	}

	wchar_t message[1024]{};
	va_list args;
	va_start(args, format);
	_vsnwprintf_s(message, _countof(message), _TRUNCATE, format, args);
	va_end(args);

	SYSTEMTIME st{};
	GetLocalTime(&st);
	wchar_t line[1200]{};
	_snwprintf_s(line, _countof(line), _TRUNCATE, L"%04u-%02u-%02u %02u:%02u:%02u.%03u [%lu] %ls\r\n",
				 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
				 GetCurrentThreadId(), message);
	OutputDebugStringW(line);

	AcquireSRWLockExclusive(&g_logLock);
	if (!g_logPath.empty())
	{
		HANDLE file = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
								  OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
		if (file != INVALID_HANDLE_VALUE)
		{
			const std::string utf8 = ToUtf8(line);
			DWORD written = 0;
			if (!utf8.empty() &&
				(!WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr) ||
				 written != utf8.size()))
			{
				OutputDebugStringW(L"SpeedyVid: log write failed\r\n");
			}
			CloseHandle(file);
		}
		else
		{
			OutputDebugStringW(L"SpeedyVid: unable to open log file\r\n");
		}
	}
	ReleaseSRWLockExclusive(&g_logLock);
}

void Log::WriteHr(const wchar_t* context, HRESULT hr)
{
	Write(L"%ls failed: %ls", context ? context : L"Operation", HResultToMessage(hr).c_str());
}

std::wstring HResultToMessage(HRESULT hr)
{
	std::wstring text;
	wchar_t* buffer = nullptr;
	const DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS;

	DWORD length = FormatMessageW(flags | FORMAT_MESSAGE_FROM_SYSTEM, nullptr, static_cast<DWORD>(hr), 0,
								  reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
	if (length == 0)
	{
		// Media Foundation error strings live in mfplat.dll.
		if (HMODULE mfplat = GetModuleHandleW(L"mfplat.dll"))
		{
			length = FormatMessageW(flags | FORMAT_MESSAGE_FROM_HMODULE, mfplat, static_cast<DWORD>(hr), 0,
									reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
		}
	}
	if (length != 0 && buffer != nullptr)
	{
		text.assign(buffer, length);
		while (!text.empty() && (text.back() == L'\r' || text.back() == L'\n' || text.back() == L' ' ||
								 text.back() == L'.'))
		{
			text.pop_back();
		}
	}
	if (buffer != nullptr)
	{
		LocalFree(buffer);
	}
	if (text.empty())
	{
		text = L"Unknown error";
	}

	wchar_t code[24]{};
	_snwprintf_s(code, _countof(code), _TRUNCATE, L" (0x%08lX)", static_cast<unsigned long>(hr));
	text += code;

	if (const wchar_t* hint = HintFor(hr))
	{
		text += L"\n";
		text += hint;
	}
	return text;
}

HRESULT LastErrorHr()
{
	const DWORD error = GetLastError();
	return error == ERROR_SUCCESS ? E_FAIL : HRESULT_FROM_WIN32(error);
}

void ReportError(HWND owner, const std::wstring& action, HRESULT hr)
{
	Log::WriteHr(action.c_str(), hr);
	const std::wstring text = action + L"\n\n" + HResultToMessage(hr);
	MessageBoxW(owner, text.c_str(), L"SpeedyVid", MB_OK | MB_ICONERROR);
}
