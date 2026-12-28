// SpeedyVid.cpp : Ultra low resource capture-device monitor.
//
// Video and audio from a capture device are wired straight into Media Foundation's GPU video
// renderer (EVR) and the audio renderer; the application never touches media buffers.

#include "framework.h"
#include "SpeedyVid.h"

#include <commctrl.h>
#include <dbt.h>
#include <mfapi.h>
#include <mferror.h>
#include <algorithm>
#include <string>
#include <vector>

#include "CapturePlayer.h"
#include "Devices.h"
#include "Dialogs.h"
#include "Log.h"
#include "Settings.h"

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mf.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "strmiids.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "oleaut32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

extern "C"
{
	// Ask hybrid-graphics drivers to run this process on the high-performance GPU.
	__declspec(dllexport) DWORD NvOptimusEnablement = 0x00000001;
	__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}

namespace
{
	constexpr wchar_t kVideoClass[] = L"SpeedyVidVideo";
	constexpr wchar_t kOverlayClass[] = L"SpeedyVidMenuOverlay";

	constexpr UINT_PTR kTimerFullscreen = 1;
	constexpr UINT_PTR kTimerReconnect = 2;
	constexpr UINT kFullscreenPollMs = 100;
	constexpr ULONGLONG kCursorHideMs = 2500;
	constexpr UINT kArrivalDelayMs = 1500;
	constexpr UINT kLostRetryMs = 3000;
	constexpr UINT kResumeDelayMs = 2000;
	constexpr int kRevealEdgePx = 2;

	// KSCATEGORY_CAPTURE and KSCATEGORY_VIDEO_CAMERA (ks.h / ksmedia.h)
	constexpr GUID kKsCategoryCapture = { 0x65E8773D, 0x8F56, 0x11D0, { 0xA3, 0xB9, 0x00, 0xA0, 0xC9, 0x22, 0x31, 0x96 } };
	constexpr GUID kKsCategoryVideoCamera = { 0xE5323777, 0xF976, 0x4F5B, { 0x9B, 0x55, 0xB9, 0x46, 0x99, 0xC4, 0x6E, 0x44 } };

	struct App
	{
		HINSTANCE instance = nullptr;
		HWND main = nullptr;
		HWND video = nullptr;
		HWND overlay = nullptr;
		HMENU menu = nullptr;
		HACCEL accel = nullptr;
		HFONT statusFont = nullptr;
		HDEVNOTIFY notifications[2] = {};
		std::wstring title = L"SpeedyVid";

		SettingsStore store;
		bool storeReady = false;
		bool saveErrorShown = false;
		AppSettings settings;
		CapturePlayer player;

		bool ready = false;             // window state restored; changes may be persisted
		bool wasMaximized = false;
		bool fullscreen = false;
		WINDOWPLACEMENT normalPlacement{ sizeof(WINDOWPLACEMENT) };
		bool overlayVisible = false;
		bool inMenuLoop = false;
		bool cursorHidden = false;
		POINT lastCursor{};
		ULONGLONG lastCursorMove = 0;

		std::wstring status;
		std::wstring audioWarning;
		bool deviceMissing = false;
		bool starting = false;
		bool startWithAudio = false;
		bool startInteractive = false;
		bool suspended = false;
	};

	App g;

	void StartPipeline(bool withAudio, bool interactive);

	// ------------------------------------------------------------------ helpers

	HWND MessageOwner()
	{
		return g.main != nullptr ? GetLastActivePopup(g.main) : nullptr;
	}

	void ShowMessage(const std::wstring& text, UINT flags)
	{
		if (MessageBoxW(MessageOwner(), text.c_str(), g.title.c_str(), flags | MB_OK) == 0)
		{
			Log::WriteHr(L"MessageBox", LastErrorHr());
		}
	}

	void SaveSettings()
	{
		if (!g.storeReady)
		{
			return;
		}
		const HRESULT hr = g.store.Save(g.settings);
		if (FAILED(hr))
		{
			Log::WriteHr(L"Saving settings", hr);
			if (!g.saveErrorShown)
			{
				g.saveErrorShown = true;
				ReportError(MessageOwner(), L"Unable to save settings to " + g.store.FilePath() + L".", hr);
			}
		}
		else
		{
			g.saveErrorShown = false;
		}
	}

	void SetStatus(const std::wstring& text)
	{
		if (text != g.status && !text.empty())
		{
			Log::Write(L"Status: %ls", text.c_str());
		}
		g.status = text;
		if (g.video != nullptr)
		{
			InvalidateRect(g.video, nullptr, FALSE);
		}
	}

	void UpdateTitle()
	{
		std::wstring text = g.title;
		if (!g.settings.videoDeviceLink.empty())
		{
			text += L" - " + g.settings.videoDeviceName;
			if (!g.audioWarning.empty())
			{
				text += L" [no audio]";
			}
		}
		if (g.main != nullptr && !SetWindowTextW(g.main, text.c_str()))
		{
			Log::WriteHr(L"SetWindowText", LastErrorHr());
		}
	}

	void UpdateExecutionState()
	{
		// Keep the display awake while monitoring, like any video player.
		const EXECUTION_STATE flags = g.player.IsRunning()
			? (ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED)
			: ES_CONTINUOUS;
		if (SetThreadExecutionState(flags) == 0)
		{
			Log::Write(L"SetThreadExecutionState(0x%08lX) failed", static_cast<unsigned long>(flags));
		}
	}

	void UpdateMenuState(bool redraw = true)
	{
		if (g.menu == nullptr)
		{
			return;
		}
		const bool hasDevice = !g.settings.videoDeviceLink.empty();
		const bool hasAudio = !g.settings.audioInputId.empty();
		const bool canSize = !g.fullscreen && g.player.HasVideo();
		auto enable = [](UINT id, bool on) {
			EnableMenuItem(g.menu, id, MF_BYCOMMAND | (on ? MF_ENABLED : MF_GRAYED));
		};
		auto check = [](UINT id, bool on) {
			CheckMenuItem(g.menu, id, MF_BYCOMMAND | (on ? MF_CHECKED : MF_UNCHECKED));
		};
		enable(IDM_DEVICE_SETTINGS, hasDevice);
		enable(IDM_DEVICE_HWSETTINGS, hasDevice);
		enable(IDM_DEVICE_MUTE, hasAudio);
		check(IDM_DEVICE_MUTE, hasAudio && g.settings.muted);
		check(IDM_VIEW_FULLSCREEN, g.fullscreen);
		check(IDM_VIEW_ALWAYSONTOP, g.settings.alwaysOnTop);
		enable(IDM_VIEW_SIZE50, canSize);
		enable(IDM_VIEW_SIZE100, canSize);
		enable(IDM_VIEW_SIZE200, canSize);
		if (redraw)
		{
			HWND owner = g.fullscreen ? g.overlay : g.main;
			if (owner != nullptr && GetMenu(owner) == g.menu)
			{
				DrawMenuBar(owner);
			}
		}
	}

	void LayoutVideo()
	{
		if (g.main == nullptr || g.video == nullptr)
		{
			return;
		}
		RECT client{};
		if (!GetClientRect(g.main, &client))
		{
			Log::WriteHr(L"GetClientRect", LastErrorHr());
			return;
		}
		if (!MoveWindow(g.video, 0, 0, client.right, client.bottom, TRUE))
		{
			Log::WriteHr(L"MoveWindow(video)", LastErrorHr());
		}
		const RECT videoClient{ 0, 0, client.right, client.bottom };
		g.player.SetLayout(videoClient, g.settings.aspect);
		InvalidateRect(g.video, nullptr, FALSE);
	}

	void CreateStatusFont()
	{
		const UINT dpi = g.main != nullptr ? GetDpiForWindow(g.main) : USER_DEFAULT_SCREEN_DPI;
		NONCLIENTMETRICSW ncm{};
		ncm.cbSize = sizeof(ncm);
		HFONT font = nullptr;
		if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, dpi))
		{
			ncm.lfMessageFont.lfHeight = MulDiv(ncm.lfMessageFont.lfHeight, 4, 3);
			font = CreateFontIndirectW(&ncm.lfMessageFont);
		}
		if (font == nullptr)
		{
			Log::Write(L"Unable to create the status font; using the system font");
		}
		if (g.statusFont != nullptr)
		{
			DeleteObject(g.statusFont);
		}
		g.statusFont = font;
	}

	// ------------------------------------------------------------------ window state

	void SaveWindowState()
	{
		if (!g.ready || g.main == nullptr)
		{
			return;
		}
		WINDOWPLACEMENT wp{ sizeof(wp) };
		if (g.fullscreen)
		{
			wp = g.normalPlacement;
		}
		else if (!GetWindowPlacement(g.main, &wp))
		{
			Log::WriteHr(L"GetWindowPlacement", LastErrorHr());
			return;
		}
		const RECT& r = wp.rcNormalPosition;
		if (r.right <= r.left || r.bottom <= r.top)
		{
			return;
		}
		const bool maximized = wp.showCmd == SW_SHOWMAXIMIZED ||
							   (wp.showCmd == SW_SHOWMINIMIZED && (wp.flags & WPF_RESTORETOMAXIMIZED) != 0);
		if (g.settings.hasWindowRect && EqualRect(&r, &g.settings.windowRect) && g.settings.maximized == maximized)
		{
			return;
		}
		g.settings.hasWindowRect = true;
		g.settings.windowRect = r;
		g.settings.maximized = maximized;
		SaveSettings();
	}

	bool MonitorRectFor(HWND hwnd, RECT& rect, bool workArea = false)
	{
		MONITORINFO mi{};
		mi.cbSize = sizeof(mi);
		HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
		if (monitor == nullptr || !GetMonitorInfoW(monitor, &mi))
		{
			Log::Write(L"GetMonitorInfo failed");
			return false;
		}
		rect = workArea ? mi.rcWork : mi.rcMonitor;
		return true;
	}

	bool ApplyTopmost()
	{
		if (!SetWindowPos(g.main, g.settings.alwaysOnTop ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
						  SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE))
		{
			Log::WriteHr(L"SetWindowPos(topmost)", LastErrorHr());
			return false;
		}
		return true;
	}

	void ResizeToVideo(int percent)
	{
		if (g.fullscreen || !g.player.HasVideo())
		{
			return;
		}
		SIZE native{};
		SIZE aspect{};
		if (!g.player.GetNativeVideoSize(native, aspect) || native.cx <= 0 || native.cy <= 0)
		{
			ShowMessage(L"The video size is not known yet.", MB_ICONINFORMATION);
			return;
		}
		LONG width = native.cx;
		LONG height = native.cy;
		int num = 0;
		int den = 0;
		if (AspectModeRatio(g.settings.aspect, num, den))
		{
			width = MulDiv(height, num, den);
		}
		else if (g.settings.aspect == AspectMode::Source && aspect.cx > 0 && aspect.cy > 0)
		{
			width = MulDiv(height, aspect.cx, aspect.cy);
		}
		width = MulDiv(width, percent, 100);
		height = MulDiv(height, percent, 100);

		if (IsZoomed(g.main))
		{
			ShowWindow(g.main, SW_RESTORE);
		}

		RECT rc{ 0, 0, width, height };
		const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(g.main, GWL_STYLE));
		const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(g.main, GWL_EXSTYLE));
		if (!AdjustWindowRectExForDpi(&rc, style, TRUE, exStyle, GetDpiForWindow(g.main)))
		{
			Log::WriteHr(L"AdjustWindowRectExForDpi", LastErrorHr());
			return;
		}
		RECT work{};
		RECT current{};
		if (!MonitorRectFor(g.main, work, true) || !GetWindowRect(g.main, &current))
		{
			return;
		}
		const int w = (std::min)(static_cast<int>(rc.right - rc.left), static_cast<int>(work.right - work.left));
		const int h = (std::min)(static_cast<int>(rc.bottom - rc.top), static_cast<int>(work.bottom - work.top));
		int x = current.left;
		int y = current.top;
		if (x + w > work.right) x = work.right - w;
		if (y + h > work.bottom) y = work.bottom - h;
		x = (std::max)(x, static_cast<int>(work.left));
		y = (std::max)(y, static_cast<int>(work.top));
		if (!SetWindowPos(g.main, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE))
		{
			Log::WriteHr(L"SetWindowPos(resize)", LastErrorHr());
			return;
		}
		SaveWindowState();
	}

	// ------------------------------------------------------------------ fullscreen

	void ShowCursorAgain()
	{
		if (!g.cursorHidden)
		{
			return;
		}
		g.cursorHidden = false;
		POINT pt{};
		if (GetCursorPos(&pt) && WindowFromPoint(pt) == g.video)
		{
			SetCursor(LoadCursorW(nullptr, IDC_ARROW));
		}
	}

	int OverlayHeight()
	{
		const UINT dpi = GetDpiForWindow(g.main);
		RECT rc{ 0, 0, 100, 0 };
		if (!AdjustWindowRectExForDpi(&rc, WS_POPUP, TRUE, WS_EX_TOOLWINDOW, dpi))
		{
			return GetSystemMetricsForDpi(SM_CYMENU, dpi);
		}
		return rc.bottom - rc.top;
	}

	void ShowOverlay(bool show)
	{
		if (show == g.overlayVisible || g.overlay == nullptr)
		{
			return;
		}
		if (show)
		{
			RECT monitor{};
			if (!MonitorRectFor(g.main, monitor))
			{
				return;
			}
			if (!SetWindowPos(g.overlay, HWND_TOP, monitor.left, monitor.top, monitor.right - monitor.left,
							  OverlayHeight(), SWP_NOACTIVATE | SWP_SHOWWINDOW))
			{
				Log::WriteHr(L"SetWindowPos(overlay)", LastErrorHr());
				return;
			}
			DrawMenuBar(g.overlay);
			ShowCursorAgain();
		}
		else
		{
			const bool wasActive = GetForegroundWindow() == g.overlay;
			ShowWindow(g.overlay, SW_HIDE);
			if (wasActive)
			{
				SetForegroundWindow(g.main);
			}
		}
		g.overlayVisible = show;
	}

	void FitFullscreen()
	{
		RECT monitor{};
		if (!MonitorRectFor(g.main, monitor))
		{
			return;
		}
		if (!SetWindowPos(g.main, nullptr, monitor.left, monitor.top, monitor.right - monitor.left,
						  monitor.bottom - monitor.top,
						  SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE))
		{
			Log::WriteHr(L"SetWindowPos(fullscreen)", LastErrorHr());
		}
	}

	void EnterFullscreen()
	{
		if (g.fullscreen || g.overlay == nullptr)
		{
			return;
		}
		WINDOWPLACEMENT wp{ sizeof(wp) };
		if (!GetWindowPlacement(g.main, &wp))
		{
			ReportError(MessageOwner(), L"Unable to switch to fullscreen.", LastErrorHr());
			return;
		}
		g.normalPlacement = wp;
		g.fullscreen = true;

		// The menu moves to a popup strip that appears when the cursor touches the top edge.
		if (!SetMenu(g.main, nullptr))
		{
			Log::WriteHr(L"SetMenu(main, null)", LastErrorHr());
		}
		if (!SetMenu(g.overlay, g.menu))
		{
			Log::WriteHr(L"SetMenu(overlay)", LastErrorHr());
		}
		const LONG_PTR style = GetWindowLongPtrW(g.main, GWL_STYLE);
		SetWindowLongPtrW(g.main, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW));
		FitFullscreen();

		GetCursorPos(&g.lastCursor);
		g.lastCursorMove = GetTickCount64();
		if (SetTimer(g.main, kTimerFullscreen, kFullscreenPollMs, nullptr) == 0)
		{
			Log::WriteHr(L"SetTimer(fullscreen)", LastErrorHr());
		}
		if (!g.settings.fullscreen)
		{
			g.settings.fullscreen = true;
			SaveSettings();
		}
		UpdateMenuState();
	}

	void ExitFullscreen()
	{
		if (!g.fullscreen)
		{
			return;
		}
		KillTimer(g.main, kTimerFullscreen);
		ShowOverlay(false);
		ShowCursorAgain();
		g.inMenuLoop = false;

		if (!SetMenu(g.overlay, nullptr))
		{
			Log::WriteHr(L"SetMenu(overlay, null)", LastErrorHr());
		}
		if (!SetMenu(g.main, g.menu))
		{
			Log::WriteHr(L"SetMenu(main)", LastErrorHr());
		}
		const LONG_PTR style = GetWindowLongPtrW(g.main, GWL_STYLE);
		SetWindowLongPtrW(g.main, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);

		WINDOWPLACEMENT wp = g.normalPlacement;
		if (wp.showCmd == SW_SHOWMINIMIZED || wp.showCmd == SW_MINIMIZE || wp.showCmd == SW_HIDE)
		{
			wp.showCmd = SW_SHOWNORMAL;
		}
		if (!SetWindowPlacement(g.main, &wp))
		{
			Log::WriteHr(L"SetWindowPlacement", LastErrorHr());
		}
		SetWindowPos(g.main, nullptr, 0, 0, 0, 0,
					 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
		g.fullscreen = false;
		g.wasMaximized = IsZoomed(g.main) != FALSE;

		g.settings.fullscreen = false;
		SaveSettings();
		LayoutVideo();
		UpdateMenuState();
	}

	void OnFullscreenTimer()
	{
		POINT pt{};
		RECT monitor{};
		if (!GetCursorPos(&pt) || !MonitorRectFor(g.main, monitor))
		{
			return;     // e.g. the secure desktop is active
		}
		const HWND foreground = GetForegroundWindow();
		const bool ours = foreground == g.main || foreground == g.overlay;
		const bool onMonitor = PtInRect(&monitor, pt) != FALSE;
		const ULONGLONG now = GetTickCount64();

		if (pt.x != g.lastCursor.x || pt.y != g.lastCursor.y)
		{
			g.lastCursor = pt;
			g.lastCursorMove = now;
			ShowCursorAgain();
		}

		if (!g.overlayVisible)
		{
			if (ours && onMonitor && pt.y <= monitor.top + kRevealEdgePx)
			{
				ShowOverlay(true);
			}
		}
		else if (!g.inMenuLoop)
		{
			RECT overlayRect{};
			GetWindowRect(g.overlay, &overlayRect);
			const int margin = MulDiv(24, static_cast<int>(GetDpiForWindow(g.main)), USER_DEFAULT_SCREEN_DPI);
			if (!ours || !onMonitor || pt.y > overlayRect.bottom + margin)
			{
				ShowOverlay(false);
			}
		}

		if (!g.cursorHidden && ours && onMonitor && !g.overlayVisible && !g.inMenuLoop &&
			now - g.lastCursorMove >= kCursorHideMs && WindowFromPoint(pt) == g.video)
		{
			g.cursorHidden = true;
			SetCursor(nullptr);
		}
	}

	// ------------------------------------------------------------------ pipeline

	void FinishPipelineUpdate()
	{
		UpdateTitle();
		UpdateMenuState();
		UpdateExecutionState();
		if (g.video != nullptr)
		{
			InvalidateRect(g.video, nullptr, FALSE);
		}
	}

	bool IsDeviceGoneError(HRESULT hr)
	{
		return hr == MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED ||
			   hr == HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED) ||
			   hr == HRESULT_FROM_WIN32(ERROR_DEVICE_REMOVED) ||
			   hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND) ||
			   hr == HRESULT_FROM_WIN32(ERROR_PATH_NOT_FOUND);
	}

	void StartPipeline(bool withAudio, bool interactive)
	{
		KillTimer(g.main, kTimerReconnect);
		g.player.Close();
		g.starting = false;
		g.deviceMissing = false;
		g.audioWarning.clear();

		AppSettings& s = g.settings;
		if (s.videoDeviceLink.empty())
		{
			SetStatus(L"No device selected.\nUse Device > Select Device to choose a capture device.");
			FinishPipelineUpdate();
			return;
		}

		SetStatus(L"Connecting to " + s.videoDeviceName + L"...");
		UpdateWindow(g.video);

		std::vector<VideoDeviceInfo> devices;
		HRESULT hr = EnumerateVideoCaptureDevices(devices);
		if (FAILED(hr))
		{
			SetStatus(L"Unable to list video capture devices.\n" + HResultToMessage(hr));
			if (interactive)
			{
				ReportError(MessageOwner(), L"Unable to list video capture devices.", hr);
			}
			FinishPipelineUpdate();
			return;
		}

		const VideoDeviceInfo* device = nullptr;
		for (const auto& d : devices)
		{
			if (SameDevicePath(d.link, s.videoDeviceLink))
			{
				device = &d;
				break;
			}
		}
		if (device == nullptr && !s.videoDeviceName.empty())
		{
			// The same model plugged into another port gets a new symbolic link.
			for (const auto& d : devices)
			{
				if (d.name == s.videoDeviceName)
				{
					device = &d;
					break;
				}
			}
		}
		if (device == nullptr)
		{
			g.deviceMissing = true;
			SetStatus(L"\"" + s.videoDeviceName + L"\" is not connected.\nWaiting for it to be plugged in...");
			FinishPipelineUpdate();
			return;
		}
		if (!SameDevicePath(device->link, s.videoDeviceLink))
		{
			Log::Write(L"Device '%ls' moved: %ls", s.videoDeviceName.c_str(), device->link.c_str());
			s.videoDeviceLink = device->link;
			SaveSettings();
		}

		std::wstring audioInput;
		if (withAudio && !s.audioInputId.empty())
		{
			std::vector<AudioDeviceInfo> inputs;
			hr = EnumerateAudioCaptureDevices(inputs);
			if (FAILED(hr))
			{
				g.audioWarning = L"Unable to list audio inputs: " + HResultToMessage(hr);
			}
			else
			{
				const AudioDeviceInfo* found = nullptr;
				for (const auto& a : inputs)
				{
					if (_wcsicmp(a.id.c_str(), s.audioInputId.c_str()) == 0)
					{
						found = &a;
						break;
					}
				}
				if (found == nullptr && !s.audioInputName.empty())
				{
					for (const auto& a : inputs)
					{
						if (a.name == s.audioInputName)
						{
							found = &a;
							break;
						}
					}
				}
				if (found != nullptr)
				{
					audioInput = found->id;
					if (_wcsicmp(found->id.c_str(), s.audioInputId.c_str()) != 0)
					{
						s.audioInputId = found->id;
						SaveSettings();
					}
				}
				else
				{
					g.audioWarning = L"Audio input \"" + s.audioInputName + L"\" is not connected.";
				}
			}
		}

		std::wstring audioOutput;
		if (!audioInput.empty() && !s.audioOutputId.empty())
		{
			std::vector<AudioDeviceInfo> outputs;
			hr = EnumerateAudioRenderDevices(outputs);
			if (SUCCEEDED(hr) && std::any_of(outputs.begin(), outputs.end(), [&](const AudioDeviceInfo& o) {
					return _wcsicmp(o.id.c_str(), s.audioOutputId.c_str()) == 0;
				}))
			{
				audioOutput = s.audioOutputId;
			}
			else
			{
				Log::Write(L"Audio output '%ls' unavailable (0x%08lX); using the default output",
						   s.audioOutputName.c_str(), static_cast<unsigned long>(hr));
			}
		}

		PlayerOpenParams params;
		params.videoLink = s.videoDeviceLink;
		params.audioInputId = audioInput;
		params.audioOutputId = audioOutput;
		params.subtype = s.videoSubtype;
		params.width = s.width;
		params.height = s.height;
		params.fpsNumerator = s.fpsNumerator;
		params.fpsDenominator = s.fpsDenominator;
		params.lowLatency = s.lowLatency;
		params.volume = s.volume;
		params.muted = s.muted;
		params.videoDelayMs = s.videoDelayMs;

		VideoFormat chosen;
		std::wstring openWarning;
		hr = g.player.Open(params, chosen, openWarning);
		if (!openWarning.empty())
		{
			g.audioWarning = openWarning;
		}
		if (FAILED(hr))
		{
			g.deviceMissing = IsDeviceGoneError(hr);
			SetStatus(L"Unable to start \"" + s.videoDeviceName + L"\".\n" + HResultToMessage(hr));
			if (interactive)
			{
				ReportError(MessageOwner(), L"Unable to start \"" + s.videoDeviceName + L"\".", hr);
			}
			FinishPipelineUpdate();
			return;
		}

		if (chosen.subtype != GUID_NULL &&
			(chosen.subtype != s.videoSubtype || chosen.width != s.width || chosen.height != s.height ||
			 chosen.fpsNumerator != s.fpsNumerator || chosen.fpsDenominator != s.fpsDenominator))
		{
			s.videoSubtype = chosen.subtype;
			s.width = chosen.width;
			s.height = chosen.height;
			s.fpsNumerator = chosen.fpsNumerator;
			s.fpsDenominator = chosen.fpsDenominator;
			SaveSettings();
		}

		g.starting = true;
		g.startWithAudio = g.player.HasAudio();
		g.startInteractive = interactive;
		SetStatus(L"Starting " + s.videoDeviceName + L"...");
		LayoutVideo();
		FinishPipelineUpdate();

		if (!g.audioWarning.empty())
		{
			Log::Write(L"Audio warning: %ls", g.audioWarning.c_str());
			if (interactive)
			{
				ShowMessage(g.audioWarning + L"\n\nThe video will play without audio.", MB_ICONWARNING);
			}
		}
	}

	void OnPlayerResult(const PlayerEventResult& result)
	{
		switch (result.kind)
		{
		case PlayerEventResult::Kind::None:
			return;

		case PlayerEventResult::Kind::Started:
			g.starting = false;
			SetStatus(L"");
			LayoutVideo();
			break;

		case PlayerEventResult::Kind::Failed:
		{
			const bool wasStarting = g.starting;
			g.starting = false;
			if (wasStarting && g.startWithAudio)
			{
				// Some audio endpoints refuse to join the session; keep the video running.
				Log::Write(L"Start with audio failed (0x%08lX); retrying video only", static_cast<unsigned long>(result.hr));
				StartPipeline(false, false);
				g.audioWarning = L"Audio could not be started: " + HResultToMessage(result.hr);
				UpdateTitle();
				return;
			}
			g.player.Close();
			if (IsDeviceGoneError(result.hr))
			{
				g.deviceMissing = true;
			}
			SetStatus(L"Playback stopped because of an error.\n" + HResultToMessage(result.hr));
			if (wasStarting && g.startInteractive)
			{
				ReportError(MessageOwner(), L"Unable to start \"" + g.settings.videoDeviceName + L"\".", result.hr);
			}
			break;
		}

		case PlayerEventResult::Kind::DeviceLost:
			g.player.Close();
			g.starting = false;
			g.deviceMissing = true;
			SetStatus(L"The capture device was disconnected or is in use by another application.\n"
					  L"Waiting for it to become available...");
			if (SetTimer(g.main, kTimerReconnect, kLostRetryMs, nullptr) == 0)
			{
				Log::WriteHr(L"SetTimer(reconnect)", LastErrorHr());
			}
			break;

		case PlayerEventResult::Kind::Ended:
			g.player.Close();
			g.starting = false;
			SetStatus(L"The device stopped sending video.\nUse Device > Select Device to restart it.");
			break;
		}
		FinishPipelineUpdate();
	}

	void OnDeviceChange(WPARAM type, LPARAM data)
	{
		if ((type != DBT_DEVICEARRIVAL && type != DBT_DEVICEREMOVECOMPLETE) || data == 0)
		{
			return;
		}
		const auto* header = reinterpret_cast<const DEV_BROADCAST_HDR*>(data);
		if (header->dbch_devicetype != DBT_DEVTYP_DEVICEINTERFACE)
		{
			return;
		}
		const auto* iface = reinterpret_cast<const DEV_BROADCAST_DEVICEINTERFACE_W*>(data);
		const std::wstring path = iface->dbcc_name;
		const std::wstring& link = g.settings.videoDeviceLink;
		if (link.empty())
		{
			return;
		}

		if (type == DBT_DEVICEREMOVECOMPLETE)
		{
			if (g.player.IsOpen() && SameDevicePath(path, link))
			{
				Log::Write(L"Device removed: %ls", path.c_str());
				PlayerEventResult lost;
				lost.kind = PlayerEventResult::Kind::DeviceLost;
				lost.hr = HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED);
				OnPlayerResult(lost);
			}
		}
		else if (g.deviceMissing && !g.player.IsOpen() && !g.suspended)
		{
			// Let the driver finish initializing before opening it.
			if (SetTimer(g.main, kTimerReconnect, kArrivalDelayMs, nullptr) == 0)
			{
				Log::WriteHr(L"SetTimer(reconnect)", LastErrorHr());
			}
		}
	}

	void RegisterDeviceNotifications(HWND hwnd)
	{
		const GUID categories[2] = { kKsCategoryCapture, kKsCategoryVideoCamera };
		for (size_t i = 0; i < 2; ++i)
		{
			DEV_BROADCAST_DEVICEINTERFACE_W filter{};
			filter.dbcc_size = sizeof(filter);
			filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
			filter.dbcc_classguid = categories[i];
			g.notifications[i] = RegisterDeviceNotificationW(hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
			if (g.notifications[i] == nullptr)
			{
				Log::WriteHr(L"RegisterDeviceNotification", LastErrorHr());
			}
		}
	}

	void UnregisterDeviceNotifications()
	{
		for (auto& n : g.notifications)
		{
			if (n != nullptr && !UnregisterDeviceNotification(n))
			{
				Log::WriteHr(L"UnregisterDeviceNotification", LastErrorHr());
			}
			n = nullptr;
		}
	}

	// ------------------------------------------------------------------ commands

	void ApplyNewSettings(const AppSettings& updated, bool interactive)
	{
		AppSettings& s = g.settings;
		const bool formatChanged = updated.videoSubtype != s.videoSubtype || updated.width != s.width ||
								   updated.height != s.height || updated.fpsNumerator != s.fpsNumerator ||
								   updated.fpsDenominator != s.fpsDenominator;
		const bool outputChanged = _wcsicmp(updated.audioOutputId.c_str(), s.audioOutputId.c_str()) != 0;
		const bool latencyChanged = updated.lowLatency != s.lowLatency;

		s.videoSubtype = updated.videoSubtype;
		s.width = updated.width;
		s.height = updated.height;
		s.fpsNumerator = updated.fpsNumerator;
		s.fpsDenominator = updated.fpsDenominator;
		s.aspect = updated.aspect;
		s.audioOutputId = updated.audioOutputId;
		s.audioOutputName = updated.audioOutputName;
		s.volume = std::clamp(updated.volume, 0, 100);
		s.muted = updated.muted;
		s.videoDelayMs = std::clamp(updated.videoDelayMs, 0, kMaxVideoDelayMs);
		s.lowLatency = updated.lowLatency;
		SaveSettings();

		const bool rebuild = formatChanged || latencyChanged || (outputChanged && !s.audioInputId.empty());
		if (rebuild || !g.player.IsOpen())
		{
			StartPipeline(true, interactive);
		}
		else
		{
			LayoutVideo();
			g.player.SetVolume(s.volume, s.muted);
			g.player.SetVideoDelay(s.videoDelayMs);
		}
		UpdateMenuState();
	}

	void OnSelectDevice()
	{
		SelectDeviceResult result;
		if (!ShowSelectDeviceDialog(g.main, g.settings, result))
		{
			return;
		}
		AppSettings& s = g.settings;
		const bool videoChanged = result.videoLink.empty() != s.videoDeviceLink.empty() ||
								  (!result.videoLink.empty() && !SameDevicePath(result.videoLink, s.videoDeviceLink));
		const bool audioChanged = _wcsicmp(result.audioId.c_str(), s.audioInputId.c_str()) != 0;

		s.videoDeviceName = result.videoName;
		s.videoDeviceLink = result.videoLink;
		s.audioInputName = result.audioName;
		s.audioInputId = result.audioId;
		if (videoChanged)
		{
			// A different device has different formats: pick automatically.
			s.videoSubtype = GUID_NULL;
			s.width = s.height = 0;
			s.fpsNumerator = s.fpsDenominator = 0;
		}
		SaveSettings();

		if (videoChanged || audioChanged || !g.player.IsRunning())
		{
			StartPipeline(true, true);
		}
		UpdateTitle();
		UpdateMenuState();
	}

	void OnSettings()
	{
		if (g.settings.videoDeviceLink.empty())
		{
			return;
		}
		SettingsDialogParams params;
		params.settings = g.settings;

		HCURSOR oldCursor = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
		if (g.player.IsOpen() && !g.player.Formats().empty())
		{
			params.formats = g.player.Formats();
		}
		else
		{
			const HRESULT hr = EnumerateVideoFormatsForDevice(g.settings.videoDeviceLink, params.formats);
			if (FAILED(hr))
			{
				params.formats.clear();
				params.formatError = HResultToMessage(hr);
				Log::WriteHr(L"Listing device formats", hr);
			}
			else if (params.formats.empty())
			{
				params.formatError = L"the device reported no video formats.";
			}
		}
		const HRESULT hrOutputs = EnumerateAudioRenderDevices(params.outputs);
		if (FAILED(hrOutputs))
		{
			params.outputs.clear();
			Log::WriteHr(L"Listing audio outputs", hrOutputs);
		}
		SetCursor(oldCursor);

		params.onApply = [](const AppSettings& updated) { ApplyNewSettings(updated, true); };
		params.onPreviewVolume = [](int volume, bool muted) { g.player.SetVolume(volume, muted); };
		params.onPreviewVideoDelay = [](int delayMs) { g.player.SetVideoDelay(delayMs); };
		ShowSettingsDialog(g.main, params);
		UpdateMenuState();
	}

	void OnHardwareSettings()
	{
		const std::wstring link = g.settings.videoDeviceLink;
		const std::wstring name = g.settings.videoDeviceName;
		if (link.empty())
		{
			return;
		}
		HRESULT hr = ShowHardwareSettings(g.main, link, name);
		if (hr == E_NOINTERFACE)
		{
			ShowMessage(L"\"" + name + L"\" does not provide its own hardware settings pages.", MB_ICONINFORMATION);
			return;
		}
		if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND))
		{
			ShowMessage(L"\"" + name + L"\" could not be found. Make sure it is connected.", MB_ICONWARNING);
			return;
		}
		if (FAILED(hr) && g.player.IsOpen())
		{
			// Some drivers allow only one open instance: release the stream and try again.
			Log::WriteHr(L"Hardware settings while streaming", hr);
			g.player.Close();
			SetStatus(L"Hardware settings are open...");
			FinishPipelineUpdate();
			hr = ShowHardwareSettings(g.main, link, name);
			StartPipeline(true, false);
		}
		if (FAILED(hr))
		{
			ReportError(MessageOwner(), L"Unable to open the hardware settings for \"" + name + L"\".", hr);
		}
	}

	void OnCommand(UINT id)
	{
		// The fullscreen menu strip stays enabled while a modal dialog disables the main window.
		const bool modalOpen = !IsWindowEnabled(g.main);
		switch (id)
		{
		case IDM_DEVICE_SELECT:
			if (!modalOpen) OnSelectDevice();
			break;
		case IDM_DEVICE_SETTINGS:
			if (!modalOpen) OnSettings();
			break;
		case IDM_DEVICE_HWSETTINGS:
			if (!modalOpen) OnHardwareSettings();
			break;
		case IDM_DEVICE_MUTE:
			if (!g.settings.audioInputId.empty())
			{
				g.settings.muted = !g.settings.muted;
				g.player.SetVolume(g.settings.volume, g.settings.muted);
				SaveSettings();
				UpdateMenuState();
			}
			break;
		case IDM_EXIT:
			if (!modalOpen) PostMessageW(g.main, WM_CLOSE, 0, 0);
			break;
		case IDM_VIEW_FULLSCREEN:
			if (g.fullscreen) ExitFullscreen(); else EnterFullscreen();
			break;
		case IDM_VIEW_EXITFULLSCREEN:
			ExitFullscreen();
			break;
		case IDM_VIEW_ALWAYSONTOP:
			g.settings.alwaysOnTop = !g.settings.alwaysOnTop;
			if (ApplyTopmost())
			{
				SaveSettings();
			}
			else
			{
				g.settings.alwaysOnTop = !g.settings.alwaysOnTop;
				ShowMessage(L"Unable to change the Always on Top setting.", MB_ICONWARNING);
			}
			UpdateMenuState();
			break;
		case IDM_VIEW_SIZE50:
			ResizeToVideo(50);
			break;
		case IDM_VIEW_SIZE100:
			ResizeToVideo(100);
			break;
		case IDM_VIEW_SIZE200:
			ResizeToVideo(200);
			break;
		default:
			break;
		}
	}

	// ------------------------------------------------------------------ window procedures

	void PaintVideo(HWND hwnd)
	{
		PAINTSTRUCT ps{};
		HDC dc = BeginPaint(hwnd, &ps);
		if (dc == nullptr)
		{
			ValidateRect(hwnd, nullptr);
			return;
		}
		RECT client{};
		GetClientRect(hwnd, &client);
		HBRUSH black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
		if (g.player.HasVideo())
		{
			// The EVR draws the picture on the GPU; only the bars around it are painted here.
			const RECT videoRect = g.player.VideoRect();
			if (!IsRectEmpty(&videoRect))
			{
				ExcludeClipRect(dc, videoRect.left, videoRect.top, videoRect.right, videoRect.bottom);
			}
			FillRect(dc, &client, black);
			g.player.Repaint();
		}
		else
		{
			FillRect(dc, &client, black);
			if (!g.status.empty())
			{
				HGDIOBJ oldFont = g.statusFont != nullptr ? SelectObject(dc, g.statusFont) : nullptr;
				SetBkMode(dc, TRANSPARENT);
				SetTextColor(dc, RGB(200, 200, 200));
				const int margin = MulDiv(16, static_cast<int>(GetDpiForWindow(hwnd)), USER_DEFAULT_SCREEN_DPI);
				RECT text = client;
				InflateRect(&text, -margin, -margin);
				RECT measure = text;
				DrawTextW(dc, g.status.c_str(), -1, &measure, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
				const int height = measure.bottom - measure.top;
				text.top = (std::max)(text.top, client.top + (client.bottom - client.top - height) / 2);
				DrawTextW(dc, g.status.c_str(), -1, &text, DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
				if (oldFont != nullptr)
				{
					SelectObject(dc, oldFont);
				}
			}
		}
		EndPaint(hwnd, &ps);
	}

	LRESULT CALLBACK VideoWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case WM_ERASEBKGND:
			return 1;
		case WM_PAINT:
			PaintVideo(hwnd);
			return 0;
		case WM_LBUTTONDBLCLK:
			PostMessageW(g.main, WM_COMMAND, MAKEWPARAM(IDM_VIEW_FULLSCREEN, 0), 0);
			return 0;
		case WM_SETCURSOR:
			if (g.cursorHidden && LOWORD(lParam) == HTCLIENT)
			{
				SetCursor(nullptr);
				return TRUE;
			}
			break;
		default:
			break;
		}
		return DefWindowProcW(hwnd, message, wParam, lParam);
	}

	LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case WM_COMMAND:
			if (g.main != nullptr)
			{
				return SendMessageW(g.main, WM_COMMAND, wParam, lParam);
			}
			break;
		case WM_INITMENUPOPUP:
			UpdateMenuState(false);
			return 0;
		case WM_ENTERMENULOOP:
			g.inMenuLoop = true;
			break;
		case WM_EXITMENULOOP:
			g.inMenuLoop = false;
			break;
		case WM_CLOSE:
			if (g.main != nullptr)
			{
				PostMessageW(g.main, WM_CLOSE, 0, 0);
			}
			return 0;
		case WM_ERASEBKGND:
			return 1;
		default:
			break;
		}
		return DefWindowProcW(hwnd, message, wParam, lParam);
	}

	LRESULT CALLBACK MainWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
	{
		switch (message)
		{
		case WM_CREATE:
		{
			g.main = hwnd;
			g.menu = GetMenu(hwnd);
			g.video = CreateWindowExW(0, kVideoClass, L"", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
									  0, 0, 0, 0, hwnd, nullptr, g.instance, nullptr);
			if (g.video == nullptr)
			{
				Log::WriteHr(L"Creating the video window", LastErrorHr());
				return -1;
			}
			g.overlay = CreateWindowExW(WS_EX_TOOLWINDOW, kOverlayClass, L"SpeedyVid Menu", WS_POPUP,
										0, 0, 0, 0, hwnd, nullptr, g.instance, nullptr);
			if (g.overlay == nullptr)
			{
				Log::WriteHr(L"Creating the fullscreen menu window", LastErrorHr());
				return -1;
			}
			g.player.Initialize(g.video, hwnd);
			CreateStatusFont();
			RegisterDeviceNotifications(hwnd);
			return 0;
		}

		case WM_SIZE:
			if (wParam != SIZE_MINIMIZED)
			{
				LayoutVideo();
				const bool maximized = wParam == SIZE_MAXIMIZED;
				if (!g.fullscreen && maximized != g.wasMaximized)
				{
					g.wasMaximized = maximized;
					SaveWindowState();
				}
			}
			return 0;

		case WM_EXITSIZEMOVE:
			SaveWindowState();
			return 0;

		case WM_GETMINMAXINFO:
		{
			auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
			const int dpi = static_cast<int>(GetDpiForWindow(hwnd));
			info->ptMinTrackSize.x = MulDiv(320, dpi, USER_DEFAULT_SCREEN_DPI);
			info->ptMinTrackSize.y = MulDiv(200, dpi, USER_DEFAULT_SCREEN_DPI);
			return 0;
		}

		case WM_DPICHANGED:
			if (g.fullscreen)
			{
				FitFullscreen();
			}
			else if (lParam != 0)
			{
				const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
				SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
							 suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
			}
			CreateStatusFont();
			LayoutVideo();
			return 0;

		case WM_DISPLAYCHANGE:
			if (g.fullscreen)
			{
				FitFullscreen();
			}
			LayoutVideo();
			return 0;

		case WM_ERASEBKGND:
			return 1;

		case WM_COMMAND:
			OnCommand(LOWORD(wParam));
			return 0;

		case WM_INITMENUPOPUP:
			UpdateMenuState(false);
			return 0;

		case WM_SYSCOMMAND:
		{
			const WPARAM command = wParam & 0xFFF0;
			if (g.fullscreen && command == SC_KEYMENU)
			{
				// Alt / Alt+letter in fullscreen opens the hidden menu strip.
				ShowOverlay(true);
				if (g.overlayVisible)
				{
					SetForegroundWindow(g.overlay);
					PostMessageW(g.overlay, WM_SYSCOMMAND, wParam, lParam);
				}
				return 0;
			}
			if ((command == SC_SCREENSAVE || command == SC_MONITORPOWER) && g.player.IsRunning())
			{
				return 0;
			}
			break;
		}

		case WM_TIMER:
			if (wParam == kTimerFullscreen)
			{
				OnFullscreenTimer();
			}
			else if (wParam == kTimerReconnect)
			{
				KillTimer(hwnd, kTimerReconnect);
				if (!g.settings.videoDeviceLink.empty() && !g.player.IsOpen() && !g.suspended)
				{
					StartPipeline(true, false);
				}
			}
			return 0;

		case WM_DEVICECHANGE:
			OnDeviceChange(wParam, lParam);
			return TRUE;

		case WM_POWERBROADCAST:
			if (wParam == PBT_APMSUSPEND)
			{
				// Release the device during sleep; most capture drivers do not survive it.
				g.suspended = true;
				if (g.player.IsOpen())
				{
					g.player.Close();
					SetStatus(L"Suspended.");
					FinishPipelineUpdate();
				}
			}
			else if (wParam == PBT_APMRESUMEAUTOMATIC && g.suspended)
			{
				g.suspended = false;
				if (!g.settings.videoDeviceLink.empty() &&
					SetTimer(hwnd, kTimerReconnect, kResumeDelayMs, nullptr) == 0)
				{
					Log::WriteHr(L"SetTimer(resume)", LastErrorHr());
				}
			}
			return TRUE;

		case WM_APP_PLAYER_EVENT:
			OnPlayerResult(g.player.HandleEvent(wParam, lParam));
			return 0;

		case WM_APP_PLAYER_QUEUE_ERROR:
			OnPlayerResult(g.player.HandleQueueError(wParam, lParam));
			return 0;

		case WM_DESTROY:
			SaveWindowState();
			g.ready = false;
			KillTimer(hwnd, kTimerFullscreen);
			KillTimer(hwnd, kTimerReconnect);
			g.player.Close();
			UnregisterDeviceNotifications();
			SetThreadExecutionState(ES_CONTINUOUS);
			if (g.statusFont != nullptr)
			{
				DeleteObject(g.statusFont);
				g.statusFont = nullptr;
			}
			PostQuitMessage(0);
			return 0;

		default:
			break;
		}
		return DefWindowProcW(hwnd, message, wParam, lParam);
	}

	// ------------------------------------------------------------------ startup

	bool RegisterClasses(HINSTANCE instance, const wchar_t* mainClass)
	{
		WNDCLASSEXW wc{};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = MainWndProc;
		wc.hInstance = instance;
		wc.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_SPEEDYVID));
		wc.hIconSm = LoadIconW(instance, MAKEINTRESOURCEW(IDI_SMALL));
		wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
		wc.lpszMenuName = MAKEINTRESOURCEW(IDC_SPEEDYVID);
		wc.lpszClassName = mainClass;
		if (RegisterClassExW(&wc) == 0)
		{
			return false;
		}

		WNDCLASSEXW video{};
		video.cbSize = sizeof(video);
		video.style = CS_DBLCLKS;
		video.lpfnWndProc = VideoWndProc;
		video.hInstance = instance;
		video.hCursor = LoadCursorW(nullptr, IDC_ARROW);
		video.lpszClassName = kVideoClass;
		if (RegisterClassExW(&video) == 0)
		{
			return false;
		}

		WNDCLASSEXW overlay{};
		overlay.cbSize = sizeof(overlay);
		overlay.lpfnWndProc = OverlayWndProc;
		overlay.hInstance = instance;
		overlay.hCursor = LoadCursorW(nullptr, IDC_ARROW);
		overlay.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_MENU + 1);
		overlay.lpszClassName = kOverlayClass;
		return RegisterClassExW(&overlay) != 0;
	}

	void RestoreWindow(int showCommand)
	{
		const AppSettings& s = g.settings;
		const bool startMinimized = showCommand == SW_MINIMIZE || showCommand == SW_SHOWMINIMIZED ||
									showCommand == SW_SHOWMINNOACTIVE;
		bool restored = false;
		if (s.hasWindowRect)
		{
			const RECT r = s.windowRect;
			if (r.right - r.left >= 100 && r.bottom - r.top >= 100 && MonitorFromRect(&r, MONITOR_DEFAULTTONULL) != nullptr)
			{
				WINDOWPLACEMENT wp{ sizeof(wp) };
				wp.rcNormalPosition = r;
				wp.ptMinPosition = { -1, -1 };
				wp.ptMaxPosition = { -1, -1 };
				wp.showCmd = startMinimized ? static_cast<UINT>(showCommand)
											: (s.maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
				restored = SetWindowPlacement(g.main, &wp) != FALSE;
				if (!restored)
				{
					Log::WriteHr(L"Restoring the window position", LastErrorHr());
				}
			}
			else
			{
				Log::Write(L"Saved window position is off-screen; using the default position");
			}
		}
		if (!restored)
		{
			const int dpi = static_cast<int>(GetDpiForWindow(g.main));
			RECT rc{ 0, 0, MulDiv(960, dpi, USER_DEFAULT_SCREEN_DPI), MulDiv(540, dpi, USER_DEFAULT_SCREEN_DPI) };
			if (AdjustWindowRectExForDpi(&rc, WS_OVERLAPPEDWINDOW, TRUE, 0, static_cast<UINT>(dpi)))
			{
				SetWindowPos(g.main, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top,
							 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
			}
			ShowWindow(g.main, showCommand);
		}
		g.wasMaximized = IsZoomed(g.main) != FALSE;
		if (s.alwaysOnTop)
		{
			ApplyTopmost();
		}
		if (s.fullscreen && !startMinimized)
		{
			EnterFullscreen();
		}
		UpdateWindow(g.main);
	}
}

int APIENTRY wWinMain(_In_ HINSTANCE hInstance,
					  _In_opt_ HINSTANCE hPrevInstance,
					  _In_ LPWSTR lpCmdLine,
					  _In_ int nCmdShow)
{
	UNREFERENCED_PARAMETER(hPrevInstance);
	UNREFERENCED_PARAMETER(lpCmdLine);

	g.instance = hInstance;
	const BOOL dpiAware = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	const HRESULT hrDpi = dpiAware ? S_OK : LastErrorHr();
	HeapSetInformation(nullptr, HeapEnableTerminationOnCorruption, nullptr, 0);

	wchar_t buffer[100] = {};
	if (LoadStringW(hInstance, IDS_APP_TITLE, buffer, ARRAYSIZE(buffer)) > 0)
	{
		g.title = buffer;
	}
	std::wstring windowClass = L"SPEEDYVID";
	if (LoadStringW(hInstance, IDC_SPEEDYVID, buffer, ARRAYSIZE(buffer)) > 0)
	{
		windowClass = buffer;
	}

	HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
	if (FAILED(hr))
	{
		ReportError(nullptr, L"Unable to initialize COM.", hr);
		return 1;
	}

	INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES };
	const BOOL commonControls = InitCommonControlsEx(&icc);

	const HRESULT hrStore = g.store.Initialize();
	Log::Initialize(SUCCEEDED(hrStore) ? g.store.Directory() : std::wstring());
	Log::Write(L"SpeedyVid starting");
	if (FAILED(hrDpi))
	{
		Log::WriteHr(L"SetProcessDpiAwarenessContext", hrDpi);
	}
	if (!commonControls)
	{
		Log::Write(L"InitCommonControlsEx failed");
	}

	if (FAILED(hrStore))
	{
		ReportError(nullptr, L"The settings folder could not be created. Settings will not be saved.", hrStore);
	}
	else
	{
		g.storeReady = true;
		const HRESULT hrLoad = g.store.Load(g.settings);
		if (FAILED(hrLoad))
		{
			ReportError(nullptr, L"The settings file " + g.store.FilePath() +
						L" could not be read. Default settings are used (an unreadable file is kept as settings.json.corrupt).",
						hrLoad);
		}
	}

	hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
	if (FAILED(hr))
	{
		ReportError(nullptr, L"Unable to start Media Foundation. Install the Media Feature Pack if this is an N edition of Windows.", hr);
		CoUninitialize();
		return 1;
	}

	// Run Media Foundation work queues under the MMCSS "Playback" class for steady A/V timing.
	DWORD mmcssTask = 0;
	const HRESULT hrMmcss = MFRegisterPlatformWithMMCSS(L"Playback", &mmcssTask, 0);
	if (FAILED(hrMmcss))
	{
		Log::WriteHr(L"MFRegisterPlatformWithMMCSS", hrMmcss);
	}

	int exitCode = 1;
	if (!RegisterClasses(hInstance, windowClass.c_str()))
	{
		ReportError(nullptr, L"Unable to register the window classes.", LastErrorHr());
	}
	else
	{
		g.accel = LoadAcceleratorsW(hInstance, MAKEINTRESOURCEW(IDC_SPEEDYVID));
		if (g.accel == nullptr)
		{
			Log::WriteHr(L"LoadAccelerators", LastErrorHr());
		}

		HWND hwnd = CreateWindowExW(0, windowClass.c_str(), g.title.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
									CW_USEDEFAULT, 0, CW_USEDEFAULT, 0, nullptr, nullptr, hInstance, nullptr);
		if (hwnd == nullptr)
		{
			ReportError(nullptr, L"Unable to create the main window.", LastErrorHr());
		}
		else
		{
			RestoreWindow(nCmdShow);
			g.ready = true;
			StartPipeline(true, false);

			MSG msg{};
			BOOL result = 0;
			while ((result = GetMessageW(&msg, nullptr, 0, 0)) != 0)
			{
				if (result == -1)
				{
					Log::WriteHr(L"GetMessage", LastErrorHr());
					break;
				}
				if (g.accel == nullptr || g.main == nullptr || !TranslateAcceleratorW(g.main, g.accel, &msg))
				{
					TranslateMessage(&msg);
					DispatchMessageW(&msg);
				}
			}
			exitCode = result == -1 ? 1 : static_cast<int>(msg.wParam);
		}
	}

	g.player.Close();
	g.main = nullptr;
	if (SUCCEEDED(hrMmcss))
	{
		MFUnregisterPlatformFromMMCSS();
	}
	hr = MFShutdown();
	if (FAILED(hr))
	{
		Log::WriteHr(L"MFShutdown", hr);
	}
	CoUninitialize();
	Log::Write(L"SpeedyVid exiting (%d)", exitCode);
	return exitCode;
}
