#pragma once

#include <windows.h>
#include <cguid.h>
#include <string>

constexpr int kMaxVideoDelayMs = 1000;

enum class AspectMode
{
	Source,     // native picture aspect (honours pixel aspect ratio), letterboxed
	Stretch,    // fill the window
	Ratio4x3,
	Ratio16x9,
	Ratio16x10,
	Ratio21x9,
};

constexpr int kAspectModeCount = 6;
const wchar_t* AspectModeKey(AspectMode mode);
const wchar_t* AspectModeDisplayName(AspectMode mode);
bool AspectModeFromKey(const std::wstring& key, AspectMode& mode);
// Returns false for Source / Stretch.
bool AspectModeRatio(AspectMode mode, int& numerator, int& denominator);

struct AppSettings
{
	// Device selection
	std::wstring videoDeviceName;
	std::wstring videoDeviceLink;       // MF symbolic link; empty = no device selected
	std::wstring audioInputName;
	std::wstring audioInputId;          // audio capture endpoint id; empty = no audio

	// Video format. GUID_NULL subtype means "choose automatically".
	GUID videoSubtype = GUID_NULL;
	UINT32 width = 0;
	UINT32 height = 0;
	UINT32 fpsNumerator = 0;
	UINT32 fpsDenominator = 0;
	AspectMode aspect = AspectMode::Source;

	// Audio output
	std::wstring audioOutputName;
	std::wstring audioOutputId;         // render endpoint id; empty = system default
	int volume = 100;                   // 0..100
	bool muted = false;
	int videoDelayMs = 0;               // 0..kMaxVideoDelayMs; holds video back to match late audio

	// Pipeline
	bool lowLatency = true;

	// View
	bool fullscreen = false;
	bool alwaysOnTop = false;
	bool maximized = false;
	bool hasWindowRect = false;
	RECT windowRect{};
};

class SettingsStore
{
public:
	// Resolves %APPDATA%\SpeedyVid and creates it if necessary.
	HRESULT Initialize();
	const std::wstring& Directory() const { return m_directory; }
	const std::wstring& FilePath() const { return m_file; }

	// S_OK: loaded. S_FALSE: no file yet, defaults were written.
	// Failure: file unreadable/corrupt; settings hold defaults (a corrupt file is preserved as *.corrupt).
	HRESULT Load(AppSettings& settings);

	// Atomic write (temp file + replace).
	HRESULT Save(const AppSettings& settings);

private:
	HRESULT EnsureDirectory() const;

	std::wstring m_directory;
	std::wstring m_file;
};
