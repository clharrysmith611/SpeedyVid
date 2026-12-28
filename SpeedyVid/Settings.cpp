#include "framework.h"
#include "Settings.h"
#include "Json.h"
#include "Log.h"

#include <shlobj.h>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>

namespace
{
	constexpr int kSettingsVersion = 1;
	constexpr LONGLONG kMaxSettingsBytes = 1024 * 1024;
	constexpr UINT32 kMaxDimension = 16384;

	struct AspectInfo
	{
		AspectMode mode;
		const wchar_t* key;
		const wchar_t* name;
		int num;
		int den;
	};

	constexpr AspectInfo kAspects[kAspectModeCount] = {
		{ AspectMode::Source,     L"source",  L"Source (native)",     0,  0 },
		{ AspectMode::Stretch,    L"stretch", L"Stretch to window",   0,  0 },
		{ AspectMode::Ratio4x3,   L"4:3",     L"4:3",                 4,  3 },
		{ AspectMode::Ratio16x9,  L"16:9",    L"16:9",               16,  9 },
		{ AspectMode::Ratio16x10, L"16:10",   L"16:10",              16, 10 },
		{ AspectMode::Ratio21x9,  L"21:9",    L"21:9",               21,  9 },
	};

	const AspectInfo& InfoFor(AspectMode mode)
	{
		for (const auto& info : kAspects)
		{
			if (info.mode == mode)
			{
				return info;
			}
		}
		return kAspects[0];
	}

	std::wstring GuidToText(const GUID& guid)
	{
		wchar_t buffer[64]{};
		if (StringFromGUID2(guid, buffer, ARRAYSIZE(buffer)) == 0)
		{
			return std::wstring();
		}
		return buffer;
	}

	bool TextToGuid(const std::wstring& text, GUID& guid)
	{
		guid = GUID_NULL;
		if (text.empty())
		{
			return true;
		}
		return SUCCEEDED(IIDFromString(text.c_str(), &guid));
	}

	std::wstring ReadString(const JsonValue& root, const wchar_t* key, const std::wstring& fallback)
	{
		const JsonValue* value = root.Find(key);
		return value ? value->AsString(fallback) : fallback;
	}

	bool ReadBool(const JsonValue& root, const wchar_t* key, bool fallback)
	{
		const JsonValue* value = root.Find(key);
		return value ? value->AsBool(fallback) : fallback;
	}

	// Reads an integer and validates its range; out-of-range values fall back to the default.
	long long ReadInt(const JsonValue& root, const wchar_t* key, long long fallback, long long minimum,
					  long long maximum)
	{
		const JsonValue* value = root.Find(key);
		if (!value)
		{
			return fallback;
		}
		const double number = value->AsNumber(static_cast<double>(fallback));
		if (!std::isfinite(number) || number < static_cast<double>(minimum) || number > static_cast<double>(maximum))
		{
			Log::Write(L"Settings: value for '%ls' out of range, using default", key);
			return fallback;
		}
		return static_cast<long long>(std::llround(number));
	}

	HRESULT ReadWholeFile(const std::wstring& path, std::string& contents)
	{
		contents.clear();
		HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
								  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
		if (file == INVALID_HANDLE_VALUE)
		{
			return LastErrorHr();
		}

		HRESULT hr = S_OK;
		LARGE_INTEGER size{};
		if (!GetFileSizeEx(file, &size))
		{
			hr = LastErrorHr();
		}
		else if (size.QuadPart < 0 || size.QuadPart > kMaxSettingsBytes)
		{
			hr = HRESULT_FROM_WIN32(ERROR_FILE_TOO_LARGE);
		}
		else
		{
			contents.resize(static_cast<size_t>(size.QuadPart));
			DWORD total = 0;
			while (total < contents.size())
			{
				DWORD read = 0;
				if (!ReadFile(file, contents.data() + total, static_cast<DWORD>(contents.size()) - total, &read,
							  nullptr))
				{
					hr = LastErrorHr();
					break;
				}
				if (read == 0)
				{
					hr = HRESULT_FROM_WIN32(ERROR_HANDLE_EOF);
					break;
				}
				total += read;
			}
		}

		if (!CloseHandle(file) && SUCCEEDED(hr))
		{
			hr = LastErrorHr();
		}
		if (FAILED(hr))
		{
			contents.clear();
		}
		return hr;
	}

	HRESULT WriteWholeFile(const std::wstring& path, const std::string& contents)
	{
		HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
								  nullptr);
		if (file == INVALID_HANDLE_VALUE)
		{
			return LastErrorHr();
		}

		HRESULT hr = S_OK;
		DWORD written = 0;
		if (!WriteFile(file, contents.data(), static_cast<DWORD>(contents.size()), &written, nullptr))
		{
			hr = LastErrorHr();
		}
		else if (written != contents.size())
		{
			hr = HRESULT_FROM_WIN32(ERROR_WRITE_FAULT);
		}
		else if (!FlushFileBuffers(file))
		{
			hr = LastErrorHr();
		}

		if (!CloseHandle(file) && SUCCEEDED(hr))
		{
			hr = LastErrorHr();
		}
		return hr;
	}

	void FromJson(const JsonValue& root, AppSettings& s)
	{
		const AppSettings defaults;

		s.videoDeviceName = ReadString(root, L"videoDeviceName", defaults.videoDeviceName);
		s.videoDeviceLink = ReadString(root, L"videoDeviceLink", defaults.videoDeviceLink);
		s.audioInputName = ReadString(root, L"audioInputName", defaults.audioInputName);
		s.audioInputId = ReadString(root, L"audioInputId", defaults.audioInputId);

		if (!TextToGuid(ReadString(root, L"videoSubtype", std::wstring()), s.videoSubtype))
		{
			Log::Write(L"Settings: invalid videoSubtype, using automatic format");
			s.videoSubtype = GUID_NULL;
		}
		s.width = static_cast<UINT32>(ReadInt(root, L"width", 0, 0, kMaxDimension));
		s.height = static_cast<UINT32>(ReadInt(root, L"height", 0, 0, kMaxDimension));
		s.fpsNumerator = static_cast<UINT32>(ReadInt(root, L"fpsNumerator", 0, 0, UINT32_MAX));
		s.fpsDenominator = static_cast<UINT32>(ReadInt(root, L"fpsDenominator", 0, 0, UINT32_MAX));
		if (s.videoSubtype == GUID_NULL || s.width == 0 || s.height == 0)
		{
			s.videoSubtype = GUID_NULL;
			s.width = s.height = s.fpsNumerator = s.fpsDenominator = 0;
		}

		if (!AspectModeFromKey(ReadString(root, L"aspectRatio", L"source"), s.aspect))
		{
			Log::Write(L"Settings: unknown aspectRatio, using source");
			s.aspect = AspectMode::Source;
		}

		s.audioOutputName = ReadString(root, L"audioOutputName", defaults.audioOutputName);
		s.audioOutputId = ReadString(root, L"audioOutputId", defaults.audioOutputId);
		s.volume = static_cast<int>(ReadInt(root, L"volume", defaults.volume, 0, 100));
		s.muted = ReadBool(root, L"muted", defaults.muted);
		s.videoDelayMs = static_cast<int>(ReadInt(root, L"videoDelayMs", defaults.videoDelayMs, 0, kMaxVideoDelayMs));
		s.lowLatency = ReadBool(root, L"lowLatency", defaults.lowLatency);

		s.fullscreen = ReadBool(root, L"fullscreen", defaults.fullscreen);
		s.alwaysOnTop = ReadBool(root, L"alwaysOnTop", defaults.alwaysOnTop);
		s.maximized = ReadBool(root, L"maximized", defaults.maximized);

		s.hasWindowRect = false;
		if (const JsonValue* window = root.Find(L"window"); window && window->IsObject())
		{
			constexpr long long kLimit = 100000;
			const long long left = ReadInt(*window, L"left", LLONG_MIN, -kLimit, kLimit);
			const long long top = ReadInt(*window, L"top", LLONG_MIN, -kLimit, kLimit);
			const long long right = ReadInt(*window, L"right", LLONG_MIN, -kLimit, kLimit);
			const long long bottom = ReadInt(*window, L"bottom", LLONG_MIN, -kLimit, kLimit);
			if (left != LLONG_MIN && top != LLONG_MIN && right != LLONG_MIN && bottom != LLONG_MIN &&
				right - left >= 100 && bottom - top >= 100)
			{
				s.windowRect = { static_cast<LONG>(left), static_cast<LONG>(top), static_cast<LONG>(right),
								 static_cast<LONG>(bottom) };
				s.hasWindowRect = true;
			}
		}
	}

	JsonValue ToJson(const AppSettings& s)
	{
		JsonValue root = JsonValue::MakeObject();
		root.Set(L"version", JsonValue::MakeNumber(kSettingsVersion));

		root.Set(L"videoDeviceName", JsonValue::MakeString(s.videoDeviceName));
		root.Set(L"videoDeviceLink", JsonValue::MakeString(s.videoDeviceLink));
		root.Set(L"audioInputName", JsonValue::MakeString(s.audioInputName));
		root.Set(L"audioInputId", JsonValue::MakeString(s.audioInputId));

		root.Set(L"videoSubtype", JsonValue::MakeString(s.videoSubtype == GUID_NULL ? std::wstring()
																					 : GuidToText(s.videoSubtype)));
		root.Set(L"width", JsonValue::MakeNumber(s.width));
		root.Set(L"height", JsonValue::MakeNumber(s.height));
		root.Set(L"fpsNumerator", JsonValue::MakeNumber(s.fpsNumerator));
		root.Set(L"fpsDenominator", JsonValue::MakeNumber(s.fpsDenominator));
		root.Set(L"aspectRatio", JsonValue::MakeString(AspectModeKey(s.aspect)));

		root.Set(L"audioOutputName", JsonValue::MakeString(s.audioOutputName));
		root.Set(L"audioOutputId", JsonValue::MakeString(s.audioOutputId));
		root.Set(L"volume", JsonValue::MakeNumber(s.volume));
		root.Set(L"muted", JsonValue::MakeBool(s.muted));
		root.Set(L"videoDelayMs", JsonValue::MakeNumber(s.videoDelayMs));
		root.Set(L"lowLatency", JsonValue::MakeBool(s.lowLatency));

		root.Set(L"fullscreen", JsonValue::MakeBool(s.fullscreen));
		root.Set(L"alwaysOnTop", JsonValue::MakeBool(s.alwaysOnTop));
		root.Set(L"maximized", JsonValue::MakeBool(s.maximized));
		if (s.hasWindowRect)
		{
			JsonValue window = JsonValue::MakeObject();
			window.Set(L"left", JsonValue::MakeNumber(s.windowRect.left));
			window.Set(L"top", JsonValue::MakeNumber(s.windowRect.top));
			window.Set(L"right", JsonValue::MakeNumber(s.windowRect.right));
			window.Set(L"bottom", JsonValue::MakeNumber(s.windowRect.bottom));
			root.Set(L"window", std::move(window));
		}
		return root;
	}
}

const wchar_t* AspectModeKey(AspectMode mode)
{
	return InfoFor(mode).key;
}

const wchar_t* AspectModeDisplayName(AspectMode mode)
{
	return InfoFor(mode).name;
}

bool AspectModeFromKey(const std::wstring& key, AspectMode& mode)
{
	for (const auto& info : kAspects)
	{
		if (_wcsicmp(info.key, key.c_str()) == 0)
		{
			mode = info.mode;
			return true;
		}
	}
	return false;
}

bool AspectModeRatio(AspectMode mode, int& numerator, int& denominator)
{
	const AspectInfo& info = InfoFor(mode);
	numerator = info.num;
	denominator = info.den;
	return info.num > 0 && info.den > 0;
}

HRESULT SettingsStore::Initialize()
{
	PWSTR appData = nullptr;
	HRESULT hr = SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &appData);
	if (FAILED(hr) || appData == nullptr)
	{
		CoTaskMemFree(appData);
		Log::WriteHr(L"SHGetKnownFolderPath(RoamingAppData)", FAILED(hr) ? hr : E_UNEXPECTED);
		return FAILED(hr) ? hr : E_UNEXPECTED;
	}
	m_directory = std::wstring(appData) + L"\\SpeedyVid";
	CoTaskMemFree(appData);
	m_file = m_directory + L"\\settings.json";
	return EnsureDirectory();
}

HRESULT SettingsStore::EnsureDirectory() const
{
	if (m_directory.empty())
	{
		return HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
	}
	if (CreateDirectoryW(m_directory.c_str(), nullptr))
	{
		return S_OK;
	}
	const DWORD error = GetLastError();
	if (error == ERROR_ALREADY_EXISTS)
	{
		const DWORD attributes = GetFileAttributesW(m_directory.c_str());
		if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
		{
			return S_OK;
		}
		return HRESULT_FROM_WIN32(ERROR_DIRECTORY);   // a file is in the way
	}
	return HRESULT_FROM_WIN32(error);
}

HRESULT SettingsStore::Load(AppSettings& settings)
{
	settings = AppSettings();
	if (m_file.empty())
	{
		return HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
	}

	std::string contents;
	HRESULT hr = ReadWholeFile(m_file, contents);
	if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) || hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND))
	{
		Log::Write(L"Settings file not found, creating defaults at %ls", m_file.c_str());
		const HRESULT saveHr = Save(settings);
		return FAILED(saveHr) ? saveHr : S_FALSE;
	}
	if (FAILED(hr))
	{
		Log::WriteHr(L"Reading settings file", hr);
		return hr;
	}

	JsonValue root;
	std::wstring error;
	if (!JsonParse(contents, root, error) || !root.IsObject())
	{
		Log::Write(L"Settings file is corrupt (%ls); resetting to defaults",
				   error.empty() ? L"root is not an object" : error.c_str());
		const std::wstring backup = m_file + L".corrupt";
		if (!MoveFileExW(m_file.c_str(), backup.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
		{
			Log::WriteHr(L"Backing up corrupt settings file", LastErrorHr());
		}
		const HRESULT saveHr = Save(settings);
		if (FAILED(saveHr))
		{
			Log::WriteHr(L"Writing default settings", saveHr);
		}
		return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
	}

	FromJson(root, settings);
	Log::Write(L"Settings loaded from %ls", m_file.c_str());
	return S_OK;
}

HRESULT SettingsStore::Save(const AppSettings& settings)
{
	if (m_file.empty())
	{
		return HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
	}

	// The folder may have been deleted while running; recreate it if necessary.
	HRESULT hr = EnsureDirectory();
	if (FAILED(hr))
	{
		Log::WriteHr(L"Creating settings directory", hr);
		return hr;
	}

	const std::string text = JsonSerialize(ToJson(settings));
	const std::wstring temp = m_file + L".tmp";

	hr = WriteWholeFile(temp, text);
	if (FAILED(hr))
	{
		Log::WriteHr(L"Writing temporary settings file", hr);
		DeleteFileW(temp.c_str());
		return hr;
	}

	if (!MoveFileExW(temp.c_str(), m_file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
	{
		hr = LastErrorHr();
		Log::WriteHr(L"Replacing settings file", hr);
		DeleteFileW(temp.c_str());
		return hr;
	}
	return S_OK;
}
