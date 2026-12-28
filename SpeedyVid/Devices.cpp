#include "framework.h"
#include "Devices.h"
#include "Log.h"

#include <mfapi.h>
#include <mferror.h>
#include <mmdeviceapi.h>
#include <propsys.h>
#include <dshow.h>
#include <olectl.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <tuple>

using Microsoft::WRL::ComPtr;

namespace
{
	// PKEY_Device_FriendlyName
	constexpr PROPERTYKEY kDeviceFriendlyName = {
		{ 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14 };

	struct NamedId
	{
		std::wstring name;
		std::wstring id;
	};

	HRESULT EnumerateMfDevices(const GUID& sourceType, const GUID& idKey, std::vector<NamedId>& out)
	{
		out.clear();

		ComPtr<IMFAttributes> attributes;
		HRESULT hr = MFCreateAttributes(&attributes, 1);
		if (FAILED(hr))
		{
			Log::WriteHr(L"MFCreateAttributes (enumeration)", hr);
			return hr;
		}
		hr = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, sourceType);
		if (FAILED(hr))
		{
			Log::WriteHr(L"SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE)", hr);
			return hr;
		}

		IMFActivate** devices = nullptr;
		UINT32 count = 0;
		hr = MFEnumDeviceSources(attributes.Get(), &devices, &count);
		if (FAILED(hr))
		{
			Log::WriteHr(L"MFEnumDeviceSources", hr);
			return hr;
		}

		for (UINT32 i = 0; i < count; ++i)
		{
			if (devices == nullptr || devices[i] == nullptr)
			{
				continue;
			}
			wchar_t* name = nullptr;
			wchar_t* id = nullptr;
			UINT32 length = 0;
			const HRESULT hrName = devices[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &name, &length);
			const HRESULT hrId = devices[i]->GetAllocatedString(idKey, &id, &length);
			if (SUCCEEDED(hrId) && id != nullptr && id[0] != L'\0')
			{
				out.push_back({ (SUCCEEDED(hrName) && name != nullptr && name[0] != L'\0') ? name : L"Unnamed device",
								id });
			}
			else
			{
				Log::WriteHr(L"Reading device identifier", FAILED(hrId) ? hrId : E_UNEXPECTED);
			}
			CoTaskMemFree(name);
			CoTaskMemFree(id);
			devices[i]->Release();
		}
		CoTaskMemFree(devices);
		return S_OK;
	}

	std::wstring NormalizeDevicePath(const std::wstring& path)
	{
		std::wstring s = path;
		if (!s.empty())
		{
			CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
		}
		// Remove the interface category GUID: "...#{category}\ref" -> "...#\ref".
		const size_t open = s.rfind(L"#{");
		if (open != std::wstring::npos)
		{
			const size_t close = s.find(L'}', open);
			if (close != std::wstring::npos)
			{
				s.erase(open + 1, close - open);
			}
		}
		if (s.rfind(L"\\\\?\\", 0) == 0 || s.rfind(L"\\\\.\\", 0) == 0)
		{
			s.erase(0, 4);
		}
		return s;
	}

	bool IsFourCcBase(const GUID& g)
	{
		static constexpr BYTE kBase[8] = { 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 };
		return g.Data2 == 0x0000 && g.Data3 == 0x0010 && memcmp(g.Data4, kBase, sizeof(kBase)) == 0;
	}

	HRESULT ReadMonikerString(IPropertyBag* bag, const wchar_t* property, std::wstring& value)
	{
		value.clear();
		VARIANT var;
		VariantInit(&var);
		HRESULT hr = bag->Read(property, &var, nullptr);
		if (SUCCEEDED(hr))
		{
			if (var.vt == VT_BSTR && var.bstrVal != nullptr)
			{
				value = var.bstrVal;
			}
			else
			{
				hr = DISP_E_TYPEMISMATCH;
			}
		}
		VariantClear(&var);
		return hr;
	}
}

HRESULT EnumerateVideoCaptureDevices(std::vector<VideoDeviceInfo>& devices)
{
	devices.clear();
	std::vector<NamedId> found;
	const HRESULT hr = EnumerateMfDevices(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID,
										  MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, found);
	if (FAILED(hr))
	{
		return hr;
	}
	for (auto& item : found)
	{
		devices.push_back({ std::move(item.name), std::move(item.id) });
	}
	return S_OK;
}

HRESULT EnumerateAudioCaptureDevices(std::vector<AudioDeviceInfo>& devices)
{
	devices.clear();
	std::vector<NamedId> found;
	const HRESULT hr = EnumerateMfDevices(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID,
										  MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_ENDPOINT_ID, found);
	if (FAILED(hr))
	{
		return hr;
	}
	for (auto& item : found)
	{
		devices.push_back({ std::move(item.name), std::move(item.id) });
	}
	return S_OK;
}

HRESULT EnumerateAudioRenderDevices(std::vector<AudioDeviceInfo>& devices)
{
	devices.clear();

	ComPtr<IMMDeviceEnumerator> enumerator;
	HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
								  IID_PPV_ARGS(&enumerator));
	if (FAILED(hr))
	{
		Log::WriteHr(L"Creating MMDeviceEnumerator", hr);
		return hr;
	}

	ComPtr<IMMDeviceCollection> collection;
	hr = enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &collection);
	if (FAILED(hr))
	{
		Log::WriteHr(L"EnumAudioEndpoints(eRender)", hr);
		return hr;
	}

	UINT count = 0;
	hr = collection->GetCount(&count);
	if (FAILED(hr))
	{
		Log::WriteHr(L"IMMDeviceCollection::GetCount", hr);
		return hr;
	}

	for (UINT i = 0; i < count; ++i)
	{
		ComPtr<IMMDevice> device;
		if (FAILED(hr = collection->Item(i, &device)) || !device)
		{
			Log::WriteHr(L"IMMDeviceCollection::Item", FAILED(hr) ? hr : E_POINTER);
			continue;
		}
		LPWSTR id = nullptr;
		if (FAILED(hr = device->GetId(&id)) || id == nullptr)
		{
			Log::WriteHr(L"IMMDevice::GetId", FAILED(hr) ? hr : E_POINTER);
			CoTaskMemFree(id);
			continue;
		}

		std::wstring name = L"Audio output";
		ComPtr<IPropertyStore> store;
		if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && store)
		{
			PROPVARIANT value;
			PropVariantInit(&value);
			if (SUCCEEDED(store->GetValue(kDeviceFriendlyName, &value)) && value.vt == VT_LPWSTR &&
				value.pwszVal != nullptr)
			{
				name = value.pwszVal;
			}
			PropVariantClear(&value);
		}
		devices.push_back({ name, id });
		CoTaskMemFree(id);
	}
	return S_OK;
}

HRESULT CreateVideoCaptureSource(const std::wstring& link, IMFMediaSource** source)
{
	if (source == nullptr)
	{
		return E_POINTER;
	}
	*source = nullptr;
	if (link.empty())
	{
		return E_INVALIDARG;
	}

	ComPtr<IMFAttributes> attributes;
	HRESULT hr = MFCreateAttributes(&attributes, 2);
	if (SUCCEEDED(hr))
	{
		hr = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID);
	}
	if (SUCCEEDED(hr))
	{
		hr = attributes->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, link.c_str());
	}
	if (SUCCEEDED(hr))
	{
		hr = MFCreateDeviceSource(attributes.Get(), source);
	}
	if (FAILED(hr))
	{
		Log::Write(L"Creating video source for %ls failed: %ls", link.c_str(), HResultToMessage(hr).c_str());
	}
	return hr;
}

HRESULT CreateAudioCaptureSource(const std::wstring& endpointId, IMFMediaSource** source)
{
	if (source == nullptr)
	{
		return E_POINTER;
	}
	*source = nullptr;
	if (endpointId.empty())
	{
		return E_INVALIDARG;
	}

	ComPtr<IMFAttributes> attributes;
	HRESULT hr = MFCreateAttributes(&attributes, 2);
	if (SUCCEEDED(hr))
	{
		hr = attributes->SetGUID(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_GUID);
	}
	if (SUCCEEDED(hr))
	{
		hr = attributes->SetString(MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_AUDCAP_ENDPOINT_ID, endpointId.c_str());
	}
	if (SUCCEEDED(hr))
	{
		hr = MFCreateDeviceSource(attributes.Get(), source);
	}
	if (FAILED(hr))
	{
		Log::Write(L"Creating audio source for %ls failed: %ls", endpointId.c_str(), HResultToMessage(hr).c_str());
	}
	return hr;
}

HRESULT EnumerateVideoFormats(IMFMediaTypeHandler* handler, std::vector<VideoFormat>& formats)
{
	formats.clear();
	if (handler == nullptr)
	{
		return E_POINTER;
	}

	DWORD count = 0;
	HRESULT hr = handler->GetMediaTypeCount(&count);
	if (FAILED(hr))
	{
		Log::WriteHr(L"IMFMediaTypeHandler::GetMediaTypeCount", hr);
		return hr;
	}

	for (DWORD i = 0; i < count; ++i)
	{
		ComPtr<IMFMediaType> type;
		if (FAILED(hr = handler->GetMediaTypeByIndex(i, &type)) || !type)
		{
			Log::WriteHr(L"IMFMediaTypeHandler::GetMediaTypeByIndex", FAILED(hr) ? hr : E_POINTER);
			continue;
		}

		GUID major = GUID_NULL;
		if (FAILED(type->GetMajorType(&major)) || major != MFMediaType_Video)
		{
			continue;
		}

		VideoFormat format;
		format.typeIndex = i;
		if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &format.subtype)) ||
			FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &format.width, &format.height)) ||
			format.width == 0 || format.height == 0)
		{
			continue;
		}
		if (FAILED(MFGetAttributeRatio(type.Get(), MF_MT_FRAME_RATE, &format.fpsNumerator, &format.fpsDenominator)) ||
			format.fpsDenominator == 0)
		{
			format.fpsNumerator = format.fpsDenominator = 0;
		}
		formats.push_back(format);
	}
	return S_OK;
}

HRESULT EnumerateVideoFormatsForDevice(const std::wstring& link, std::vector<VideoFormat>& formats)
{
	formats.clear();

	ComPtr<IMFMediaSource> source;
	HRESULT hr = CreateVideoCaptureSource(link, &source);
	if (FAILED(hr))
	{
		return hr;
	}

	ComPtr<IMFPresentationDescriptor> pd;
	hr = source->CreatePresentationDescriptor(&pd);
	if (SUCCEEDED(hr))
	{
		DWORD streams = 0;
		hr = pd->GetStreamDescriptorCount(&streams);
		bool found = false;
		for (DWORD i = 0; SUCCEEDED(hr) && i < streams && !found; ++i)
		{
			BOOL selected = FALSE;
			ComPtr<IMFStreamDescriptor> sd;
			ComPtr<IMFMediaTypeHandler> handler;
			GUID major = GUID_NULL;
			if (FAILED(pd->GetStreamDescriptorByIndex(i, &selected, &sd)) ||
				FAILED(sd->GetMediaTypeHandler(&handler)) || FAILED(handler->GetMajorType(&major)) ||
				major != MFMediaType_Video)
			{
				continue;
			}
			hr = EnumerateVideoFormats(handler.Get(), formats);
			found = true;
		}
		if (SUCCEEDED(hr) && !found)
		{
			hr = MF_E_INVALIDSTREAMNUMBER;
		}
	}
	if (FAILED(hr))
	{
		Log::WriteHr(L"Enumerating device formats", hr);
	}

	const HRESULT hrShutdown = source->Shutdown();
	if (FAILED(hrShutdown))
	{
		Log::WriteHr(L"IMFMediaSource::Shutdown (format enumeration)", hrShutdown);
	}
	return hr;
}

int SubtypePreference(const GUID& subtype)
{
	if (subtype == MFVideoFormat_NV12) return 50;
	if (subtype == MFVideoFormat_YUY2) return 45;
	if (subtype == MFVideoFormat_UYVY) return 40;
	if (subtype == MFVideoFormat_I420 || subtype == MFVideoFormat_IYUV || subtype == MFVideoFormat_YV12) return 35;
	if (subtype == MFVideoFormat_RGB32 || subtype == MFVideoFormat_ARGB32) return 30;
	if (subtype == MFVideoFormat_RGB24) return 25;
	if (subtype == MFVideoFormat_P010) return 20;
	if (subtype == MFVideoFormat_MJPG) return 10;
	if (subtype == MFVideoFormat_H264) return 6;
	if (subtype == MFVideoFormat_HEVC) return 5;
	return 15;
}

std::wstring SubtypeDisplayName(const GUID& subtype)
{
	struct Entry { const GUID* guid; const wchar_t* name; };
	static const Entry kNames[] = {
		{ &MFVideoFormat_NV12,   L"NV12 (uncompressed 4:2:0)" },
		{ &MFVideoFormat_YUY2,   L"YUY2 (uncompressed 4:2:2)" },
		{ &MFVideoFormat_UYVY,   L"UYVY (uncompressed 4:2:2)" },
		{ &MFVideoFormat_I420,   L"I420 (uncompressed 4:2:0)" },
		{ &MFVideoFormat_IYUV,   L"IYUV (uncompressed 4:2:0)" },
		{ &MFVideoFormat_YV12,   L"YV12 (uncompressed 4:2:0)" },
		{ &MFVideoFormat_P010,   L"P010 (uncompressed 10-bit 4:2:0)" },
		{ &MFVideoFormat_RGB32,  L"RGB32 (uncompressed)" },
		{ &MFVideoFormat_ARGB32, L"ARGB32 (uncompressed)" },
		{ &MFVideoFormat_RGB24,  L"RGB24 (uncompressed)" },
		{ &MFVideoFormat_MJPG,   L"MJPG (Motion JPEG)" },
		{ &MFVideoFormat_H264,   L"H.264 (compressed)" },
		{ &MFVideoFormat_HEVC,   L"HEVC / H.265 (compressed)" },
	};
	for (const auto& entry : kNames)
	{
		if (*entry.guid == subtype)
		{
			return entry.name;
		}
	}

	if (IsFourCcBase(subtype) && subtype.Data1 > 0xFF)
	{
		wchar_t fourcc[5]{};
		for (int i = 0; i < 4; ++i)
		{
			const wchar_t c = static_cast<wchar_t>((subtype.Data1 >> (8 * i)) & 0xFF);
			fourcc[i] = (c >= 0x20 && c < 0x7F) ? c : L'?';
		}
		return fourcc;
	}

	wchar_t buffer[64]{};
	if (StringFromGUID2(subtype, buffer, ARRAYSIZE(buffer)) == 0)
	{
		return L"Unknown";
	}
	return buffer;
}

std::wstring FrameRateText(UINT32 numerator, UINT32 denominator)
{
	if (numerator == 0 || denominator == 0)
	{
		return L"Device default";
	}
	const double fps = static_cast<double>(numerator) / denominator;
	wchar_t buffer[32]{};
	if (std::fabs(fps - std::round(fps)) < 0.005)
	{
		_snwprintf_s(buffer, _countof(buffer), _TRUNCATE, L"%.0f fps", fps);
	}
	else
	{
		_snwprintf_s(buffer, _countof(buffer), _TRUNCATE, L"%.2f fps", fps);
	}
	return buffer;
}

int ChooseVideoFormat(const std::vector<VideoFormat>& formats, const GUID& subtype, UINT32 width, UINT32 height,
					  UINT32 fpsNumerator, UINT32 fpsDenominator)
{
	if (formats.empty())
	{
		return -1;
	}

	if (subtype != GUID_NULL && width != 0 && height != 0)
	{
		const double wanted = fpsDenominator ? static_cast<double>(fpsNumerator) / fpsDenominator : 0.0;

		// 1) Exact encoder + resolution, closest frame rate.
		int best = -1;
		double bestDiff = 0.0;
		for (size_t i = 0; i < formats.size(); ++i)
		{
			const VideoFormat& f = formats[i];
			if (f.subtype == subtype && f.width == width && f.height == height)
			{
				const double diff = std::fabs(f.Fps() - wanted);
				if (best < 0 || diff < bestDiff)
				{
					best = static_cast<int>(i);
					bestDiff = diff;
				}
			}
		}
		if (best >= 0)
		{
			return best;
		}

		// 2) Same resolution with any encoder, closest frame rate, then cheapest encoder.
		int bestPref = -1;
		for (size_t i = 0; i < formats.size(); ++i)
		{
			const VideoFormat& f = formats[i];
			if (f.width == width && f.height == height)
			{
				const double diff = std::fabs(f.Fps() - wanted);
				const int pref = SubtypePreference(f.subtype);
				if (best < 0 || diff < bestDiff - 0.01 || (std::fabs(diff - bestDiff) <= 0.01 && pref > bestPref))
				{
					best = static_cast<int>(i);
					bestDiff = diff;
					bestPref = pref;
				}
			}
		}
		if (best >= 0)
		{
			return best;
		}
		Log::Write(L"Requested format %ux%u not available, choosing automatically", width, height);
	}

	// Automatic: maximize pixel throughput up to 1080p60, prefer cheap-to-display encoders,
	// then the smallest frame (lowest resource use).
	constexpr double kMaxArea = 1920.0 * 1080.0;
	constexpr double kMaxFps = 60.0;
	int best = 0;
	auto score = [&](const VideoFormat& f) {
		const double area = static_cast<double>(f.width) * f.height;
		const double fps = f.fpsDenominator ? f.Fps() : 30.0;
		return std::make_tuple(std::min(area, kMaxArea) * std::min(fps, kMaxFps), SubtypePreference(f.subtype),
							   -area);
	};
	for (size_t i = 1; i < formats.size(); ++i)
	{
		if (score(formats[i]) > score(formats[static_cast<size_t>(best)]))
		{
			best = static_cast<int>(i);
		}
	}
	return best;
}

bool SameDevicePath(const std::wstring& a, const std::wstring& b)
{
	if (a.empty() || b.empty())
	{
		return false;
	}
	return NormalizeDevicePath(a) == NormalizeDevicePath(b);
}

HRESULT ShowHardwareSettings(HWND owner, const std::wstring& link, const std::wstring& name)
{
	ComPtr<ICreateDevEnum> devEnum;
	HRESULT hr = CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&devEnum));
	if (FAILED(hr))
	{
		Log::WriteHr(L"Creating SystemDeviceEnum", hr);
		return hr;
	}

	ComPtr<IEnumMoniker> monikers;
	hr = devEnum->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &monikers, 0);
	if (FAILED(hr))
	{
		Log::WriteHr(L"CreateClassEnumerator(VideoInputDeviceCategory)", hr);
		return hr;
	}
	if (hr == S_FALSE || !monikers)
	{
		return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
	}

	// Match by device path first; fall back to the friendly name.
	ComPtr<IMoniker> pathMatch;
	ComPtr<IMoniker> nameMatch;
	ComPtr<IMoniker> moniker;
	while (!pathMatch && monikers->Next(1, &moniker, nullptr) == S_OK)
	{
		ComPtr<IPropertyBag> bag;
		if (SUCCEEDED(moniker->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&bag))) && bag)
		{
			std::wstring value;
			if (SUCCEEDED(ReadMonikerString(bag.Get(), L"DevicePath", value)) && SameDevicePath(value, link))
			{
				pathMatch = moniker;
			}
			else if (!nameMatch && SUCCEEDED(ReadMonikerString(bag.Get(), L"FriendlyName", value)) &&
					 _wcsicmp(value.c_str(), name.c_str()) == 0)
			{
				nameMatch = moniker;
			}
		}
		moniker.Reset();
	}

	ComPtr<IMoniker> chosen = pathMatch ? pathMatch : nameMatch;
	if (!chosen)
	{
		Log::Write(L"No DirectShow filter found for %ls", name.c_str());
		return HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
	}

	ComPtr<IBaseFilter> filter;
	hr = chosen->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&filter));
	if (FAILED(hr))
	{
		Log::WriteHr(L"Binding device filter", hr);
		return hr;
	}

	ComPtr<ISpecifyPropertyPages> pages;
	hr = filter.As(&pages);
	if (FAILED(hr))
	{
		return E_NOINTERFACE;
	}

	CAUUID uuids{};
	hr = pages->GetPages(&uuids);
	if (FAILED(hr))
	{
		Log::WriteHr(L"ISpecifyPropertyPages::GetPages", hr);
		CoTaskMemFree(uuids.pElems);
		return hr;
	}
	if (uuids.cElems == 0 || uuids.pElems == nullptr)
	{
		CoTaskMemFree(uuids.pElems);
		return E_NOINTERFACE;
	}

	IUnknown* object = filter.Get();
	hr = OleCreatePropertyFrame(owner, 0, 0, name.c_str(), 1, &object, uuids.cElems, uuids.pElems,
								LOCALE_USER_DEFAULT, 0, nullptr);
	CoTaskMemFree(uuids.pElems);
	if (FAILED(hr))
	{
		Log::WriteHr(L"OleCreatePropertyFrame", hr);
	}
	return hr;
}
