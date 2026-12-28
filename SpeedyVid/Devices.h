#pragma once

#include <windows.h>
#include <mfidl.h>
#include <string>
#include <vector>

struct VideoDeviceInfo
{
	std::wstring name;
	std::wstring link;      // MF symbolic link
};

struct AudioDeviceInfo
{
	std::wstring name;
	std::wstring id;        // audio endpoint id
};

struct VideoFormat
{
	GUID subtype = GUID_NULL;
	UINT32 width = 0;
	UINT32 height = 0;
	UINT32 fpsNumerator = 0;
	UINT32 fpsDenominator = 0;
	DWORD typeIndex = 0;    // index in the stream's native media type list

	double Fps() const { return fpsDenominator ? static_cast<double>(fpsNumerator) / fpsDenominator : 0.0; }
};

HRESULT EnumerateVideoCaptureDevices(std::vector<VideoDeviceInfo>& devices);
HRESULT EnumerateAudioCaptureDevices(std::vector<AudioDeviceInfo>& devices);
HRESULT EnumerateAudioRenderDevices(std::vector<AudioDeviceInfo>& devices);

HRESULT CreateVideoCaptureSource(const std::wstring& link, IMFMediaSource** source);
HRESULT CreateAudioCaptureSource(const std::wstring& endpointId, IMFMediaSource** source);

// Lists the native formats of a video stream.
HRESULT EnumerateVideoFormats(IMFMediaTypeHandler* handler, std::vector<VideoFormat>& formats);
// Opens the device temporarily to list its native formats.
HRESULT EnumerateVideoFormatsForDevice(const std::wstring& link, std::vector<VideoFormat>& formats);

// Best match for the requested format (subtype GUID_NULL = automatic). Returns -1 if formats is empty.
int ChooseVideoFormat(const std::vector<VideoFormat>& formats, const GUID& subtype, UINT32 width, UINT32 height,
					  UINT32 fpsNumerator, UINT32 fpsDenominator);

// Ranking used to order encoders (higher = cheaper to display).
int SubtypePreference(const GUID& subtype);
std::wstring SubtypeDisplayName(const GUID& subtype);
std::wstring FrameRateText(UINT32 numerator, UINT32 denominator);

// Device interface paths differ only by interface category between MF / DirectShow / PnP notifications.
bool SameDevicePath(const std::wstring& a, const std::wstring& b);

// Opens the device driver's own property pages (vendor hardware UI).
HRESULT ShowHardwareSettings(HWND owner, const std::wstring& link, const std::wstring& name);
