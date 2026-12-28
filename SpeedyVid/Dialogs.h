#pragma once

#include <windows.h>
#include <functional>
#include <string>
#include <vector>

#include "Devices.h"
#include "Settings.h"

struct SelectDeviceResult
{
	std::wstring videoName;
	std::wstring videoLink;     // empty = no device
	std::wstring audioName;
	std::wstring audioId;       // empty = no audio
};

// Returns true when the user confirmed with OK.
bool ShowSelectDeviceDialog(HWND owner, const AppSettings& current, SelectDeviceResult& result);

struct SettingsDialogParams
{
	AppSettings settings;                       // last applied settings (updated on Apply / OK)
	std::vector<VideoFormat> formats;           // device native formats; empty when unavailable
	std::wstring formatError;                   // why formats are unavailable
	std::vector<AudioDeviceInfo> outputs;       // audio render endpoints
	std::function<void(const AppSettings&)> onApply;
	std::function<void(int volume, bool muted)> onPreviewVolume;
	std::function<void(int delayMs)> onPreviewVideoDelay;
};

void ShowSettingsDialog(HWND owner, SettingsDialogParams& params);
