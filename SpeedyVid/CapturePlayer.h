#pragma once

#include <windows.h>
#include <mfidl.h>
#include <evr.h>
#include <wrl/client.h>
#include <string>
#include <vector>

#include "Devices.h"
#include "Settings.h"
#include "VideoDelay.h"

// Posted to the notify window: wParam = IMFMediaEvent* (ownership transferred), lParam = session generation.
constexpr UINT WM_APP_PLAYER_EVENT = WM_APP + 1;
// Posted when the event queue itself fails: wParam = HRESULT, lParam = session generation.
constexpr UINT WM_APP_PLAYER_QUEUE_ERROR = WM_APP + 2;

struct PlayerOpenParams
{
	std::wstring videoLink;
	std::wstring audioInputId;      // empty = video only
	std::wstring audioOutputId;     // empty = default endpoint
	GUID subtype = GUID_NULL;       // GUID_NULL = automatic
	UINT32 width = 0;
	UINT32 height = 0;
	UINT32 fpsNumerator = 0;
	UINT32 fpsDenominator = 0;
	bool lowLatency = true;
	int volume = 100;
	bool muted = false;
	int videoDelayMs = 0;           // holds video back to line up with late audio
};

struct PlayerEventResult
{
	enum class Kind { None, Started, Failed, DeviceLost, Ended };
	Kind kind = Kind::None;
	HRESULT hr = S_OK;
};

class SessionCallback;

// Wires capture devices directly to the GPU video renderer (EVR) and the audio renderer (SAR).
// Media buffers never pass through application code; the Media Session presentation clock
// (driven by the audio renderer) keeps audio and video synchronized.
class CapturePlayer
{
public:
	CapturePlayer() = default;
	~CapturePlayer();
	CapturePlayer(const CapturePlayer&) = delete;
	CapturePlayer& operator=(const CapturePlayer&) = delete;

	void Initialize(HWND videoWindow, HWND notifyWindow);

	// Builds the pipeline and starts it asynchronously. 'chosen' receives the format actually used.
	// 'audioWarning' is set when audio was requested but could not be opened (video still plays).
	HRESULT Open(const PlayerOpenParams& params, VideoFormat& chosen, std::wstring& audioWarning);
	void Close();

	PlayerEventResult HandleEvent(WPARAM wParam, LPARAM lParam);
	PlayerEventResult HandleQueueError(WPARAM wParam, LPARAM lParam);

	void SetLayout(const RECT& client, AspectMode aspect);
	void SetVolume(int volume, bool muted);
	void SetVideoDelay(int delayMs);    // applies live, without rebuilding the pipeline
	void Repaint();

	bool IsOpen() const { return m_session != nullptr; }
	bool IsRunning() const { return m_running; }
	bool HasVideo() const { return m_display != nullptr; }
	bool HasAudio() const { return m_hasAudio; }
	bool GetNativeVideoSize(SIZE& size, SIZE& aspect) const;
	const RECT& VideoRect() const { return m_videoRect; }
	const std::vector<VideoFormat>& Formats() const { return m_formats; }

private:
	HRESULT ConfigureStreams(IMFPresentationDescriptor* pd, const PlayerOpenParams& params, VideoFormat& chosen);
	HRESULT BuildTopology(IMFPresentationDescriptor* pd, const PlayerOpenParams& params, IMFTopology** topology);
	HRESULT AddBranch(IMFTopology* topology, IMFPresentationDescriptor* pd, IMFStreamDescriptor* sd,
					  const GUID& major, const PlayerOpenParams& params);
	HRESULT OnTopologyReady();
	void ApplyLayout();
	void ApplyVolume();

	HWND m_videoWindow = nullptr;
	HWND m_notifyWindow = nullptr;
	UINT m_generation = 0;

	Microsoft::WRL::ComPtr<IMFMediaSession> m_session;
	Microsoft::WRL::ComPtr<IMFMediaSource> m_source;        // aggregate or video source
	Microsoft::WRL::ComPtr<IMFMediaSource> m_videoSource;
	Microsoft::WRL::ComPtr<IMFMediaSource> m_audioSource;
	Microsoft::WRL::ComPtr<IMFVideoDisplayControl> m_display;
	Microsoft::WRL::ComPtr<IMFSimpleAudioVolume> m_volume;
	Microsoft::WRL::ComPtr<VideoDelayTransform> m_videoDelay;
	SessionCallback* m_callback = nullptr;

	std::vector<VideoFormat> m_formats;
	bool m_hasAudio = false;
	bool m_running = false;
	int m_volumeLevel = 100;
	bool m_muted = false;
	RECT m_client{};
	RECT m_videoRect{};
	AspectMode m_aspect = AspectMode::Source;
};
