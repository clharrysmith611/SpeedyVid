#include "framework.h"
#include "Dialogs.h"
#include "Log.h"
#include "Resource.h"

#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <utility>

namespace
{
	constexpr LPARAM kItemNone = -1;          // "(None)" / "System default"
	constexpr LPARAM kItemSavedMissing = -2;  // previously saved device that is not connected now

	std::wstring ToLower(std::wstring s)
	{
		if (!s.empty())
		{
			CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
		}
		return s;
	}

	int AddListItem(HWND list, const std::wstring& text, LPARAM data)
	{
		const LRESULT index = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
		if (index == LB_ERR || index == LB_ERRSPACE)
		{
			Log::Write(L"LB_ADDSTRING failed for '%ls'", text.c_str());
			return -1;
		}
		SendMessageW(list, LB_SETITEMDATA, static_cast<WPARAM>(index), data);
		return static_cast<int>(index);
	}

	int AddComboItem(HWND combo, const std::wstring& text, LPARAM data)
	{
		const LRESULT index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
		if (index == CB_ERR || index == CB_ERRSPACE)
		{
			Log::Write(L"CB_ADDSTRING failed for '%ls'", text.c_str());
			return -1;
		}
		SendMessageW(combo, CB_SETITEMDATA, static_cast<WPARAM>(index), data);
		return static_cast<int>(index);
	}

	// Returns false when nothing is selected.
	bool GetComboData(HWND combo, LPARAM& data)
	{
		const LRESULT index = SendMessageW(combo, CB_GETCURSEL, 0, 0);
		if (index == CB_ERR)
		{
			return false;
		}
		data = SendMessageW(combo, CB_GETITEMDATA, static_cast<WPARAM>(index), 0);
		return data != CB_ERR;
	}

	bool GetListData(HWND list, LPARAM& data)
	{
		const LRESULT index = SendMessageW(list, LB_GETCURSEL, 0, 0);
		if (index == LB_ERR)
		{
			return false;
		}
		data = SendMessageW(list, LB_GETITEMDATA, static_cast<WPARAM>(index), 0);
		return data != LB_ERR;
	}

	void SelectComboData(HWND combo, LPARAM data)
	{
		const LRESULT count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
		for (LRESULT i = 0; i < count; ++i)
		{
			if (SendMessageW(combo, CB_GETITEMDATA, static_cast<WPARAM>(i), 0) == data)
			{
				SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(i), 0);
				return;
			}
		}
	}

	// ------------------------------------------------------------------ Select Device

	struct SelectDeviceState
	{
		const AppSettings* current = nullptr;
		SelectDeviceResult* result = nullptr;
		std::vector<VideoDeviceInfo> video;
		std::vector<AudioDeviceInfo> audio;
		bool audioTouched = false;
	};

	void PopulateVideoList(HWND dlg, SelectDeviceState& st, const std::wstring& selectLink,
						   const std::wstring& selectName)
	{
		HWND list = GetDlgItem(dlg, IDC_VIDEO_LIST);
		SendMessageW(list, LB_RESETCONTENT, 0, 0);

		const HRESULT hr = EnumerateVideoCaptureDevices(st.video);
		if (FAILED(hr))
		{
			st.video.clear();
			ReportError(dlg, L"Unable to list video capture devices.", hr);
		}

		int selection = AddListItem(list, L"(None)", kItemNone);
		bool matched = false;
		for (size_t i = 0; i < st.video.size(); ++i)
		{
			// Disambiguate identical device names (e.g. two of the same capture card).
			std::wstring label = st.video[i].name;
			const auto sameNameBefore = std::count_if(st.video.begin(), st.video.begin() + static_cast<ptrdiff_t>(i),
													  [&](const VideoDeviceInfo& d) { return d.name == st.video[i].name; });
			if (sameNameBefore > 0)
			{
				label += L" (#" + std::to_wstring(sameNameBefore + 1) + L")";
			}
			const int index = AddListItem(list, label, static_cast<LPARAM>(i));
			if (index >= 0 && !matched && SameDevicePath(st.video[i].link, selectLink))
			{
				selection = index;
				matched = true;
			}
		}
		if (!matched && !selectLink.empty())
		{
			// The device may have moved to another port: match by name, else keep it as "not connected".
			for (size_t i = 0; i < st.video.size() && !matched; ++i)
			{
				if (st.video[i].name == selectName)
				{
					const LRESULT count = SendMessageW(list, LB_GETCOUNT, 0, 0);
					for (LRESULT j = 0; j < count; ++j)
					{
						if (SendMessageW(list, LB_GETITEMDATA, static_cast<WPARAM>(j), 0) == static_cast<LPARAM>(i))
						{
							selection = static_cast<int>(j);
							matched = true;
							break;
						}
					}
				}
			}
			if (!matched)
			{
				const int index = AddListItem(list, selectName + L" (not connected)", kItemSavedMissing);
				if (index >= 0)
				{
					selection = index;
				}
			}
		}
		SendMessageW(list, LB_SETCURSEL, static_cast<WPARAM>(selection < 0 ? 0 : selection), 0);
	}

	void PopulateAudioCombo(HWND dlg, SelectDeviceState& st, const std::wstring& selectId,
							const std::wstring& selectName)
	{
		HWND combo = GetDlgItem(dlg, IDC_AUDIO_IN);
		SendMessageW(combo, CB_RESETCONTENT, 0, 0);

		const HRESULT hr = EnumerateAudioCaptureDevices(st.audio);
		if (FAILED(hr))
		{
			st.audio.clear();
			ReportError(dlg, L"Unable to list audio input devices.", hr);
		}

		int selection = AddComboItem(combo, L"(None - video only)", kItemNone);
		bool matched = false;
		for (size_t i = 0; i < st.audio.size(); ++i)
		{
			const int index = AddComboItem(combo, st.audio[i].name, static_cast<LPARAM>(i));
			if (index >= 0 && !matched && _wcsicmp(st.audio[i].id.c_str(), selectId.c_str()) == 0)
			{
				selection = index;
				matched = true;
			}
		}
		if (!matched && !selectId.empty())
		{
			const int index = AddComboItem(combo, selectName + L" (not connected)", kItemSavedMissing);
			if (index >= 0)
			{
				selection = index;
			}
		}
		SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selection < 0 ? 0 : selection), 0);
	}

	// Capture cards and webcams usually name their audio endpoint after the device,
	// e.g. "Microphone (Logitech BRIO)" or "Digital Audio Interface (Cam Link 4K)".
	void AutoMatchAudio(HWND dlg, SelectDeviceState& st)
	{
		if (st.audioTouched)
		{
			return;
		}
		LPARAM data = kItemNone;
		HWND combo = GetDlgItem(dlg, IDC_AUDIO_IN);
		if (!GetListData(GetDlgItem(dlg, IDC_VIDEO_LIST), data) || data < 0 ||
			static_cast<size_t>(data) >= st.video.size())
		{
			return;
		}
		const std::wstring videoName = ToLower(st.video[static_cast<size_t>(data)].name);
		for (size_t i = 0; i < st.audio.size(); ++i)
		{
			const std::wstring audioName = ToLower(st.audio[i].name);
			if (!videoName.empty() && audioName.find(videoName) != std::wstring::npos)
			{
				SelectComboData(combo, static_cast<LPARAM>(i));
				return;
			}
		}
	}

	void CurrentSelection(HWND dlg, const SelectDeviceState& st, SelectDeviceResult& out)
	{
		out = SelectDeviceResult();
		LPARAM data = kItemNone;
		if (GetListData(GetDlgItem(dlg, IDC_VIDEO_LIST), data))
		{
			if (data >= 0 && static_cast<size_t>(data) < st.video.size())
			{
				out.videoName = st.video[static_cast<size_t>(data)].name;
				out.videoLink = st.video[static_cast<size_t>(data)].link;
			}
			else if (data == kItemSavedMissing)
			{
				out.videoName = st.current->videoDeviceName;
				out.videoLink = st.current->videoDeviceLink;
			}
		}
		data = kItemNone;
		if (GetComboData(GetDlgItem(dlg, IDC_AUDIO_IN), data))
		{
			if (data >= 0 && static_cast<size_t>(data) < st.audio.size())
			{
				out.audioName = st.audio[static_cast<size_t>(data)].name;
				out.audioId = st.audio[static_cast<size_t>(data)].id;
			}
			else if (data == kItemSavedMissing)
			{
				out.audioName = st.current->audioInputName;
				out.audioId = st.current->audioInputId;
			}
		}
	}

	INT_PTR CALLBACK SelectDeviceProc(HWND dlg, UINT message, WPARAM wParam, LPARAM lParam)
	{
		auto* st = reinterpret_cast<SelectDeviceState*>(GetWindowLongPtrW(dlg, DWLP_USER));
		switch (message)
		{
		case WM_INITDIALOG:
		{
			st = reinterpret_cast<SelectDeviceState*>(lParam);
			SetWindowLongPtrW(dlg, DWLP_USER, lParam);
			HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
			PopulateVideoList(dlg, *st, st->current->videoDeviceLink, st->current->videoDeviceName);
			PopulateAudioCombo(dlg, *st, st->current->audioInputId, st->current->audioInputName);
			SetCursor(old);
			return TRUE;
		}
		case WM_COMMAND:
			if (st == nullptr)
			{
				break;
			}
			switch (LOWORD(wParam))
			{
			case IDC_VIDEO_LIST:
				if (HIWORD(wParam) == LBN_SELCHANGE)
				{
					AutoMatchAudio(dlg, *st);
				}
				else if (HIWORD(wParam) == LBN_DBLCLK)
				{
					CurrentSelection(dlg, *st, *st->result);
					EndDialog(dlg, IDOK);
				}
				return TRUE;
			case IDC_AUDIO_IN:
				if (HIWORD(wParam) == CBN_SELCHANGE)
				{
					st->audioTouched = true;
				}
				return TRUE;
			case IDC_REFRESH:
			{
				SelectDeviceResult current;
				CurrentSelection(dlg, *st, current);
				HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
				PopulateVideoList(dlg, *st, current.videoLink, current.videoName);
				PopulateAudioCombo(dlg, *st, current.audioId, current.audioName);
				SetCursor(old);
				return TRUE;
			}
			case IDOK:
				CurrentSelection(dlg, *st, *st->result);
				EndDialog(dlg, IDOK);
				return TRUE;
			case IDCANCEL:
				EndDialog(dlg, IDCANCEL);
				return TRUE;
			}
			break;
		}
		return FALSE;
	}

	// ------------------------------------------------------------------ Settings

	struct SettingsState
	{
		SettingsDialogParams* params = nullptr;
		std::vector<GUID> encoders;
		std::vector<std::pair<UINT32, UINT32>> resolutions;
		std::vector<std::pair<UINT32, UINT32>> rates;
	};

	void PopulateEncoders(HWND dlg, SettingsState& st, const GUID& select)
	{
		HWND combo = GetDlgItem(dlg, IDC_ENCODER);
		SendMessageW(combo, CB_RESETCONTENT, 0, 0);
		st.encoders.clear();
		for (const auto& f : st.params->formats)
		{
			if (std::find(st.encoders.begin(), st.encoders.end(), f.subtype) == st.encoders.end())
			{
				st.encoders.push_back(f.subtype);
			}
		}
		std::stable_sort(st.encoders.begin(), st.encoders.end(), [](const GUID& a, const GUID& b) {
			return SubtypePreference(a) > SubtypePreference(b);
		});
		int selection = 0;
		for (size_t i = 0; i < st.encoders.size(); ++i)
		{
			const int index = AddComboItem(combo, SubtypeDisplayName(st.encoders[i]), static_cast<LPARAM>(i));
			if (index >= 0 && st.encoders[i] == select)
			{
				selection = index;
			}
		}
		SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selection), 0);
	}

	bool SelectedEncoder(HWND dlg, const SettingsState& st, GUID& subtype)
	{
		LPARAM data = 0;
		if (!GetComboData(GetDlgItem(dlg, IDC_ENCODER), data) || data < 0 ||
			static_cast<size_t>(data) >= st.encoders.size())
		{
			return false;
		}
		subtype = st.encoders[static_cast<size_t>(data)];
		return true;
	}

	bool SelectedResolution(HWND dlg, const SettingsState& st, UINT32& width, UINT32& height)
	{
		LPARAM data = 0;
		if (!GetComboData(GetDlgItem(dlg, IDC_RESOLUTION), data) || data < 0 ||
			static_cast<size_t>(data) >= st.resolutions.size())
		{
			return false;
		}
		width = st.resolutions[static_cast<size_t>(data)].first;
		height = st.resolutions[static_cast<size_t>(data)].second;
		return true;
	}

	bool SelectedRate(HWND dlg, const SettingsState& st, UINT32& numerator, UINT32& denominator)
	{
		LPARAM data = 0;
		if (!GetComboData(GetDlgItem(dlg, IDC_FRAMERATE), data) || data < 0 ||
			static_cast<size_t>(data) >= st.rates.size())
		{
			return false;
		}
		numerator = st.rates[static_cast<size_t>(data)].first;
		denominator = st.rates[static_cast<size_t>(data)].second;
		return true;
	}

	void PopulateRates(HWND dlg, SettingsState& st, UINT32 selectNum, UINT32 selectDen)
	{
		HWND combo = GetDlgItem(dlg, IDC_FRAMERATE);
		SendMessageW(combo, CB_RESETCONTENT, 0, 0);
		st.rates.clear();

		GUID subtype = GUID_NULL;
		UINT32 width = 0;
		UINT32 height = 0;
		if (!SelectedEncoder(dlg, st, subtype) || !SelectedResolution(dlg, st, width, height))
		{
			return;
		}
		for (const auto& f : st.params->formats)
		{
			if (f.subtype == subtype && f.width == width && f.height == height)
			{
				const std::pair<UINT32, UINT32> rate{ f.fpsNumerator, f.fpsDenominator };
				if (std::find(st.rates.begin(), st.rates.end(), rate) == st.rates.end())
				{
					st.rates.push_back(rate);
				}
			}
		}
		auto fps = [](const std::pair<UINT32, UINT32>& r) {
			return r.second ? static_cast<double>(r.first) / r.second : 0.0;
		};
		std::sort(st.rates.begin(), st.rates.end(), [&](const auto& a, const auto& b) { return fps(a) > fps(b); });

		const double wanted = selectDen ? static_cast<double>(selectNum) / selectDen : -1.0;
		int selection = 0;
		double bestDiff = 1e9;
		for (size_t i = 0; i < st.rates.size(); ++i)
		{
			const int index = AddComboItem(combo, FrameRateText(st.rates[i].first, st.rates[i].second),
										   static_cast<LPARAM>(i));
			const double diff = std::fabs(fps(st.rates[i]) - wanted);
			if (index >= 0 && wanted >= 0.0 && diff < bestDiff)
			{
				bestDiff = diff;
				selection = index;
			}
		}
		SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selection), 0);
	}

	void PopulateResolutions(HWND dlg, SettingsState& st, UINT32 selectWidth, UINT32 selectHeight)
	{
		HWND combo = GetDlgItem(dlg, IDC_RESOLUTION);
		SendMessageW(combo, CB_RESETCONTENT, 0, 0);
		st.resolutions.clear();

		GUID subtype = GUID_NULL;
		if (!SelectedEncoder(dlg, st, subtype))
		{
			return;
		}
		for (const auto& f : st.params->formats)
		{
			if (f.subtype == subtype)
			{
				const std::pair<UINT32, UINT32> size{ f.width, f.height };
				if (std::find(st.resolutions.begin(), st.resolutions.end(), size) == st.resolutions.end())
				{
					st.resolutions.push_back(size);
				}
			}
		}
		std::sort(st.resolutions.begin(), st.resolutions.end(), [](const auto& a, const auto& b) {
			const unsigned long long areaA = static_cast<unsigned long long>(a.first) * a.second;
			const unsigned long long areaB = static_cast<unsigned long long>(b.first) * b.second;
			return areaA != areaB ? areaA > areaB : a.first > b.first;
		});

		int selection = 0;
		for (size_t i = 0; i < st.resolutions.size(); ++i)
		{
			const std::wstring label = std::to_wstring(st.resolutions[i].first) + L" x " +
									   std::to_wstring(st.resolutions[i].second);
			const int index = AddComboItem(combo, label, static_cast<LPARAM>(i));
			if (index >= 0 && st.resolutions[i].first == selectWidth && st.resolutions[i].second == selectHeight)
			{
				selection = index;
			}
		}
		SendMessageW(combo, CB_SETCURSEL, static_cast<WPARAM>(selection), 0);
	}

	void UpdateVolumeLabel(HWND dlg)
	{
		const LRESULT pos = SendDlgItemMessageW(dlg, IDC_VOLUME, TBM_GETPOS, 0, 0);
		const std::wstring text = std::to_wstring(pos) + L"%";
		SetDlgItemTextW(dlg, IDC_VOLUME_LABEL, text.c_str());
	}

	void PreviewVolume(HWND dlg, const SettingsState& st)
	{
		if (st.params->onPreviewVolume)
		{
			const int volume = static_cast<int>(SendDlgItemMessageW(dlg, IDC_VOLUME, TBM_GETPOS, 0, 0));
			const bool muted = IsDlgButtonChecked(dlg, IDC_MUTE) == BST_CHECKED;
			st.params->onPreviewVolume(volume, muted);
		}
	}

	void UpdateVideoDelayLabel(HWND dlg)
	{
		const LRESULT pos = SendDlgItemMessageW(dlg, IDC_VIDEO_DELAY, TBM_GETPOS, 0, 0);
		const std::wstring text = std::to_wstring(pos) + L" ms";
		SetDlgItemTextW(dlg, IDC_VIDEO_DELAY_LABEL, text.c_str());
	}

	void PreviewVideoDelay(HWND dlg, const SettingsState& st)
	{
		if (st.params->onPreviewVideoDelay)
		{
			st.params->onPreviewVideoDelay(static_cast<int>(SendDlgItemMessageW(dlg, IDC_VIDEO_DELAY, TBM_GETPOS, 0, 0)));
		}
	}

	void InitSettingsDialog(HWND dlg, SettingsState& st)
	{
		const AppSettings& s = st.params->settings;

		if (st.params->formats.empty())
		{
			EnableWindow(GetDlgItem(dlg, IDC_ENCODER), FALSE);
			EnableWindow(GetDlgItem(dlg, IDC_RESOLUTION), FALSE);
			EnableWindow(GetDlgItem(dlg, IDC_FRAMERATE), FALSE);
			const std::wstring text = L"Device formats unavailable" +
				(st.params->formatError.empty() ? std::wstring(L".") : L": " + st.params->formatError);
			SetDlgItemTextW(dlg, IDC_FORMAT_STATUS, text.c_str());
		}
		else
		{
			// Show the format that is (or will be) actually used.
			const int index = ChooseVideoFormat(st.params->formats, s.videoSubtype, s.width, s.height,
												s.fpsNumerator, s.fpsDenominator);
			const VideoFormat& f = st.params->formats[static_cast<size_t>(index < 0 ? 0 : index)];
			PopulateEncoders(dlg, st, f.subtype);
			PopulateResolutions(dlg, st, f.width, f.height);
			PopulateRates(dlg, st, f.fpsNumerator, f.fpsDenominator);
		}

		HWND aspect = GetDlgItem(dlg, IDC_ASPECT);
		for (int i = 0; i < kAspectModeCount; ++i)
		{
			AddComboItem(aspect, AspectModeDisplayName(static_cast<AspectMode>(i)), i);
		}
		SelectComboData(aspect, static_cast<LPARAM>(s.aspect));

		HWND output = GetDlgItem(dlg, IDC_AUDIO_OUT);
		int selection = AddComboItem(output, L"System default", kItemNone);
		bool matched = s.audioOutputId.empty();
		for (size_t i = 0; i < st.params->outputs.size(); ++i)
		{
			const int index = AddComboItem(output, st.params->outputs[i].name, static_cast<LPARAM>(i));
			if (index >= 0 && !matched && _wcsicmp(st.params->outputs[i].id.c_str(), s.audioOutputId.c_str()) == 0)
			{
				selection = index;
				matched = true;
			}
		}
		if (!matched)
		{
			const std::wstring name = (s.audioOutputName.empty() ? L"Saved output" : s.audioOutputName) +
									  std::wstring(L" (not connected)");
			const int index = AddComboItem(output, name, kItemSavedMissing);
			if (index >= 0)
			{
				selection = index;
			}
		}
		SendMessageW(output, CB_SETCURSEL, static_cast<WPARAM>(selection < 0 ? 0 : selection), 0);

		SendDlgItemMessageW(dlg, IDC_VOLUME, TBM_SETRANGE, FALSE, MAKELPARAM(0, 100));
		SendDlgItemMessageW(dlg, IDC_VOLUME, TBM_SETPAGESIZE, 0, 10);
		SendDlgItemMessageW(dlg, IDC_VOLUME, TBM_SETPOS, TRUE, s.volume);
		UpdateVolumeLabel(dlg);
		CheckDlgButton(dlg, IDC_MUTE, s.muted ? BST_CHECKED : BST_UNCHECKED);
		SendDlgItemMessageW(dlg, IDC_VIDEO_DELAY, TBM_SETRANGE, FALSE, MAKELPARAM(0, kMaxVideoDelayMs));
		SendDlgItemMessageW(dlg, IDC_VIDEO_DELAY, TBM_SETLINESIZE, 0, 5);
		SendDlgItemMessageW(dlg, IDC_VIDEO_DELAY, TBM_SETPAGESIZE, 0, 50);
		SendDlgItemMessageW(dlg, IDC_VIDEO_DELAY, TBM_SETPOS, TRUE, std::clamp(s.videoDelayMs, 0, kMaxVideoDelayMs));
		UpdateVideoDelayLabel(dlg);
		CheckDlgButton(dlg, IDC_LOWLATENCY, s.lowLatency ? BST_CHECKED : BST_UNCHECKED);
	}

	AppSettings CollectSettings(HWND dlg, const SettingsState& st)
	{
		AppSettings s = st.params->settings;

		GUID subtype = GUID_NULL;
		UINT32 width = 0;
		UINT32 height = 0;
		UINT32 num = 0;
		UINT32 den = 0;
		if (!st.params->formats.empty() && SelectedEncoder(dlg, st, subtype) &&
			SelectedResolution(dlg, st, width, height))
		{
			if (!SelectedRate(dlg, st, num, den))
			{
				num = den = 0;
			}
			s.videoSubtype = subtype;
			s.width = width;
			s.height = height;
			s.fpsNumerator = num;
			s.fpsDenominator = den;
		}

		LPARAM data = 0;
		if (GetComboData(GetDlgItem(dlg, IDC_ASPECT), data) && data >= 0 && data < kAspectModeCount)
		{
			s.aspect = static_cast<AspectMode>(data);
		}

		if (GetComboData(GetDlgItem(dlg, IDC_AUDIO_OUT), data))
		{
			if (data == kItemNone)
			{
				s.audioOutputId.clear();
				s.audioOutputName.clear();
			}
			else if (data >= 0 && static_cast<size_t>(data) < st.params->outputs.size())
			{
				s.audioOutputId = st.params->outputs[static_cast<size_t>(data)].id;
				s.audioOutputName = st.params->outputs[static_cast<size_t>(data)].name;
			}
		}

		s.volume = static_cast<int>(SendDlgItemMessageW(dlg, IDC_VOLUME, TBM_GETPOS, 0, 0));
		s.volume = std::clamp(s.volume, 0, 100);
		s.muted = IsDlgButtonChecked(dlg, IDC_MUTE) == BST_CHECKED;
		s.videoDelayMs = static_cast<int>(SendDlgItemMessageW(dlg, IDC_VIDEO_DELAY, TBM_GETPOS, 0, 0));
		s.videoDelayMs = std::clamp(s.videoDelayMs, 0, kMaxVideoDelayMs);
		s.lowLatency = IsDlgButtonChecked(dlg, IDC_LOWLATENCY) == BST_CHECKED;
		return s;
	}

	void ApplySettings(HWND dlg, SettingsState& st)
	{
		const AppSettings updated = CollectSettings(dlg, st);
		HCURSOR old = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
		if (st.params->onApply)
		{
			st.params->onApply(updated);
		}
		SetCursor(old);
		st.params->settings = updated;
	}

	INT_PTR CALLBACK SettingsProc(HWND dlg, UINT message, WPARAM wParam, LPARAM lParam)
	{
		auto* st = reinterpret_cast<SettingsState*>(GetWindowLongPtrW(dlg, DWLP_USER));
		switch (message)
		{
		case WM_INITDIALOG:
			st = reinterpret_cast<SettingsState*>(lParam);
			SetWindowLongPtrW(dlg, DWLP_USER, lParam);
			InitSettingsDialog(dlg, *st);
			return TRUE;

		case WM_HSCROLL:
			if (st != nullptr && reinterpret_cast<HWND>(lParam) == GetDlgItem(dlg, IDC_VOLUME))
			{
				UpdateVolumeLabel(dlg);
				PreviewVolume(dlg, *st);
				return TRUE;
			}
			if (st != nullptr && reinterpret_cast<HWND>(lParam) == GetDlgItem(dlg, IDC_VIDEO_DELAY))
			{
				UpdateVideoDelayLabel(dlg);
				PreviewVideoDelay(dlg, *st);
				return TRUE;
			}
			break;

		case WM_COMMAND:
			if (st == nullptr)
			{
				break;
			}
			switch (LOWORD(wParam))
			{
			case IDC_ENCODER:
				if (HIWORD(wParam) == CBN_SELCHANGE)
				{
					UINT32 w = 0, h = 0, n = 0, d = 0;
					SelectedResolution(dlg, *st, w, h);
					SelectedRate(dlg, *st, n, d);
					PopulateResolutions(dlg, *st, w, h);
					PopulateRates(dlg, *st, n, d);
				}
				return TRUE;
			case IDC_RESOLUTION:
				if (HIWORD(wParam) == CBN_SELCHANGE)
				{
					UINT32 n = 0, d = 0;
					SelectedRate(dlg, *st, n, d);
					PopulateRates(dlg, *st, n, d);
				}
				return TRUE;
			case IDC_MUTE:
				if (HIWORD(wParam) == BN_CLICKED)
				{
					PreviewVolume(dlg, *st);
				}
				return TRUE;
			case IDC_APPLY:
				ApplySettings(dlg, *st);
				return TRUE;
			case IDOK:
				ApplySettings(dlg, *st);
				EndDialog(dlg, IDOK);
				return TRUE;
			case IDCANCEL:
				// Undo any live volume / video delay preview.
				if (st->params->onPreviewVolume)
				{
					st->params->onPreviewVolume(st->params->settings.volume, st->params->settings.muted);
				}
				if (st->params->onPreviewVideoDelay)
				{
					st->params->onPreviewVideoDelay(st->params->settings.videoDelayMs);
				}
				EndDialog(dlg, IDCANCEL);
				return TRUE;
			}
			break;
		}
		return FALSE;
	}
}

bool ShowSelectDeviceDialog(HWND owner, const AppSettings& current, SelectDeviceResult& result)
{
	SelectDeviceState state;
	state.current = &current;
	state.result = &result;
	const INT_PTR rc = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SELECTDEVICE), owner,
									   SelectDeviceProc, reinterpret_cast<LPARAM>(&state));
	if (rc == -1 || rc == 0)
	{
		ReportError(owner, L"Unable to open the Select Device dialog.", LastErrorHr());
		return false;
	}
	return rc == IDOK;
}

void ShowSettingsDialog(HWND owner, SettingsDialogParams& params)
{
	SettingsState state;
	state.params = &params;
	const INT_PTR rc = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SETTINGS), owner,
									   SettingsProc, reinterpret_cast<LPARAM>(&state));
	if (rc == -1 || rc == 0)
	{
		ReportError(owner, L"Unable to open the Settings dialog.", LastErrorHr());
	}
}
