#include "framework.h"
#include "CapturePlayer.h"
#include "Log.h"

#include <mfapi.h>
#include <mferror.h>
#include <new>

using Microsoft::WRL::ComPtr;

// Receives Media Session events on a Media Foundation work-queue thread and forwards them to the UI
// thread. One instance per session so late events from a closed session can be recognized and dropped.
class SessionCallback final : public IMFAsyncCallback
{
public:
	SessionCallback(HWND notifyWindow, UINT generation)
		: m_notifyWindow(notifyWindow), m_generation(generation)
	{
		m_closedEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	}

	HANDLE ClosedEvent() const { return m_closedEvent; }

	STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override
	{
		if (ppv == nullptr)
		{
			return E_POINTER;
		}
		if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFAsyncCallback))
		{
			*ppv = static_cast<IMFAsyncCallback*>(this);
			AddRef();
			return S_OK;
		}
		*ppv = nullptr;
		return E_NOINTERFACE;
	}

	STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&m_refCount)); }

	STDMETHODIMP_(ULONG) Release() override
	{
		const LONG count = InterlockedDecrement(&m_refCount);
		if (count == 0)
		{
			delete this;
		}
		return static_cast<ULONG>(count);
	}

	STDMETHODIMP GetParameters(DWORD*, DWORD*) override { return E_NOTIMPL; }

	STDMETHODIMP Invoke(IMFAsyncResult* result) override
	{
		if (result == nullptr)
		{
			return E_POINTER;
		}

		ComPtr<IUnknown> state;
		ComPtr<IMFMediaEventGenerator> generator;
		HRESULT hr = result->GetState(&state);
		if (SUCCEEDED(hr))
		{
			hr = state.As(&generator);
		}
		ComPtr<IMFMediaEvent> event;
		if (SUCCEEDED(hr))
		{
			hr = generator->EndGetEvent(result, &event);
		}
		if (FAILED(hr) || !event)
		{
			// The session was shut down or its queue broke; nothing more will arrive.
			if (hr != MF_E_SHUTDOWN)
			{
				Log::WriteHr(L"Media Session EndGetEvent", FAILED(hr) ? hr : E_POINTER);
				PostQueueError(FAILED(hr) ? hr : E_POINTER);
			}
			SetEvent(m_closedEvent);
			return S_OK;
		}

		MediaEventType type = MEUnknown;
		if (SUCCEEDED(event->GetType(&type)) && type == MESessionClosed)
		{
			SetEvent(m_closedEvent);
			return S_OK;
		}

		hr = generator->BeginGetEvent(this, state.Get());
		if (FAILED(hr))
		{
			Log::WriteHr(L"Media Session BeginGetEvent", hr);
			PostQueueError(hr);
			SetEvent(m_closedEvent);
		}

		IMFMediaEvent* raw = event.Detach();
		if (!PostMessageW(m_notifyWindow, WM_APP_PLAYER_EVENT, reinterpret_cast<WPARAM>(raw),
						  static_cast<LPARAM>(m_generation)))
		{
			Log::WriteHr(L"Posting media event to UI", LastErrorHr());
			raw->Release();
		}
		return S_OK;
	}

private:
	~SessionCallback()
	{
		if (m_closedEvent != nullptr)
		{
			CloseHandle(m_closedEvent);
		}
	}

	void PostQueueError(HRESULT hr)
	{
		if (!PostMessageW(m_notifyWindow, WM_APP_PLAYER_QUEUE_ERROR, static_cast<WPARAM>(hr),
						  static_cast<LPARAM>(m_generation)))
		{
			Log::WriteHr(L"Posting queue error to UI", LastErrorHr());
		}
	}

	LONG m_refCount = 1;
	HWND m_notifyWindow;
	UINT m_generation;
	HANDLE m_closedEvent = nullptr;
};

namespace
{
	constexpr DWORD kCloseTimeoutMs = 5000;

	// Waits while still dispatching cross-thread SendMessage calls (the video renderer may send
	// messages to our window during shutdown, which would otherwise deadlock).
	bool WaitDispatchingSentMessages(HANDLE handle, DWORD timeoutMs)
	{
		const ULONGLONG deadline = GetTickCount64() + timeoutMs;
		for (;;)
		{
			const ULONGLONG now = GetTickCount64();
			if (now >= deadline)
			{
				return false;
			}
			const DWORD result = MsgWaitForMultipleObjectsEx(1, &handle, static_cast<DWORD>(deadline - now),
															 QS_SENDMESSAGE, 0);
			if (result == WAIT_OBJECT_0)
			{
				return true;
			}
			if (result == WAIT_OBJECT_0 + 1)
			{
				MSG msg;
				PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
				continue;
			}
			if (result == WAIT_FAILED)
			{
				Log::WriteHr(L"MsgWaitForMultipleObjectsEx", LastErrorHr());
			}
			return false;
		}
	}

	void ShutdownSource(IMFMediaSource* source, const wchar_t* what)
	{
		if (source == nullptr)
		{
			return;
		}
		const HRESULT hr = source->Shutdown();
		if (FAILED(hr) && hr != MF_E_SHUTDOWN)
		{
			Log::WriteHr(what, hr);
		}
	}

	RECT FitAspect(const RECT& bounds, int numerator, int denominator)
	{
		const LONG width = bounds.right - bounds.left;
		const LONG height = bounds.bottom - bounds.top;
		if (width <= 0 || height <= 0 || numerator <= 0 || denominator <= 0)
		{
			return bounds;
		}
		LONG w = width;
		LONG h = MulDiv(width, denominator, numerator);
		if (h > height)
		{
			h = height;
			w = MulDiv(height, numerator, denominator);
		}
		RECT r;
		r.left = bounds.left + (width - w) / 2;
		r.top = bounds.top + (height - h) / 2;
		r.right = r.left + w;
		r.bottom = r.top + h;
		return r;
	}
}

CapturePlayer::~CapturePlayer()
{
	Close();
}

void CapturePlayer::Initialize(HWND videoWindow, HWND notifyWindow)
{
	m_videoWindow = videoWindow;
	m_notifyWindow = notifyWindow;
}

HRESULT CapturePlayer::Open(const PlayerOpenParams& params, VideoFormat& chosen, std::wstring& audioWarning)
{
	Close();
	audioWarning.clear();
	chosen = VideoFormat();
	m_volumeLevel = params.volume;
	m_muted = params.muted;

	if (m_videoWindow == nullptr || m_notifyWindow == nullptr)
	{
		return E_UNEXPECTED;
	}

	++m_generation;
	Log::Write(L"Opening device %ls (audio: %ls)", params.videoLink.c_str(),
			   params.audioInputId.empty() ? L"none" : params.audioInputId.c_str());

	HRESULT hr = CreateVideoCaptureSource(params.videoLink, &m_videoSource);
	if (FAILED(hr))
	{
		Close();
		return hr;
	}

	if (!params.audioInputId.empty())
	{
		const HRESULT hrAudio = CreateAudioCaptureSource(params.audioInputId, &m_audioSource);
		if (FAILED(hrAudio))
		{
			audioWarning = L"Audio input could not be opened: " + HResultToMessage(hrAudio);
			m_audioSource.Reset();
		}
	}

	if (m_audioSource)
	{
		// One aggregate source = one presentation descriptor = one clock for both streams.
		ComPtr<IMFCollection> collection;
		HRESULT hrAggregate = MFCreateCollection(&collection);
		if (SUCCEEDED(hrAggregate))
		{
			hrAggregate = collection->AddElement(m_videoSource.Get());
		}
		if (SUCCEEDED(hrAggregate))
		{
			hrAggregate = collection->AddElement(m_audioSource.Get());
		}
		if (SUCCEEDED(hrAggregate))
		{
			hrAggregate = MFCreateAggregateSource(collection.Get(), &m_source);
		}
		if (FAILED(hrAggregate))
		{
			Log::WriteHr(L"MFCreateAggregateSource", hrAggregate);
			audioWarning = L"Audio could not be combined with video: " + HResultToMessage(hrAggregate);
			ShutdownSource(m_audioSource.Get(), L"Audio source shutdown");
			m_audioSource.Reset();
			m_source.Reset();
		}
	}
	if (!m_source)
	{
		m_source = m_videoSource;
	}

	ComPtr<IMFPresentationDescriptor> pd;
	hr = m_source->CreatePresentationDescriptor(&pd);
	if (FAILED(hr))
	{
		Log::WriteHr(L"CreatePresentationDescriptor", hr);
		Close();
		return hr;
	}

	hr = ConfigureStreams(pd.Get(), params, chosen);
	if (FAILED(hr))
	{
		Close();
		return hr;
	}
	if (!params.audioInputId.empty() && m_audioSource && !m_hasAudio && audioWarning.empty())
	{
		audioWarning = L"The audio device did not provide an audio stream.";
	}

	hr = MFCreateMediaSession(nullptr, &m_session);
	if (FAILED(hr))
	{
		Log::WriteHr(L"MFCreateMediaSession", hr);
		Close();
		return hr;
	}

	m_callback = new (std::nothrow) SessionCallback(m_notifyWindow, m_generation);
	if (m_callback == nullptr)
	{
		Close();
		return E_OUTOFMEMORY;
	}
	if (m_callback->ClosedEvent() == nullptr)
	{
		hr = LastErrorHr();
		Log::WriteHr(L"CreateEvent", hr);
		Close();
		return hr;
	}

	hr = m_session->BeginGetEvent(m_callback, m_session.Get());
	if (FAILED(hr))
	{
		Log::WriteHr(L"IMFMediaSession::BeginGetEvent", hr);
		Close();
		return hr;
	}

	ComPtr<IMFTopology> topology;
	hr = BuildTopology(pd.Get(), params, &topology);
	if (SUCCEEDED(hr))
	{
		hr = m_session->SetTopology(0, topology.Get());
		if (FAILED(hr))
		{
			Log::WriteHr(L"IMFMediaSession::SetTopology", hr);
		}
	}
	if (FAILED(hr))
	{
		Close();
		return hr;
	}

	Log::Write(L"Pipeline queued: %ls %ux%u @ %ls, audio %ls", SubtypeDisplayName(chosen.subtype).c_str(),
			   chosen.width, chosen.height, FrameRateText(chosen.fpsNumerator, chosen.fpsDenominator).c_str(),
			   m_hasAudio ? L"on" : L"off");
	return S_OK;
}

HRESULT CapturePlayer::ConfigureStreams(IMFPresentationDescriptor* pd, const PlayerOpenParams& params,
										VideoFormat& chosen)
{
	DWORD count = 0;
	HRESULT hr = pd->GetStreamDescriptorCount(&count);
	if (FAILED(hr))
	{
		Log::WriteHr(L"GetStreamDescriptorCount", hr);
		return hr;
	}

	bool videoSelected = false;
	bool audioSelected = false;
	for (DWORD i = 0; i < count; ++i)
	{
		BOOL selected = FALSE;
		ComPtr<IMFStreamDescriptor> sd;
		ComPtr<IMFMediaTypeHandler> handler;
		GUID major = GUID_NULL;
		hr = pd->GetStreamDescriptorByIndex(i, &selected, &sd);
		if (SUCCEEDED(hr))
		{
			hr = sd->GetMediaTypeHandler(&handler);
		}
		if (SUCCEEDED(hr))
		{
			hr = handler->GetMajorType(&major);
		}
		if (FAILED(hr))
		{
			Log::WriteHr(L"Inspecting stream descriptor", hr);
			pd->DeselectStream(i);
			continue;
		}

		if (major == MFMediaType_Video && !videoSelected)
		{
			hr = EnumerateVideoFormats(handler.Get(), m_formats);
			if (FAILED(hr))
			{
				return hr;
			}
			if (m_formats.empty())
			{
				Log::Write(L"Video stream reports no usable formats");
				return MF_E_INVALIDMEDIATYPE;
			}

			int index = ChooseVideoFormat(m_formats, params.subtype, params.width, params.height,
										  params.fpsNumerator, params.fpsDenominator);
			ComPtr<IMFMediaType> type;
			hr = handler->GetMediaTypeByIndex(m_formats[static_cast<size_t>(index)].typeIndex, &type);
			if (SUCCEEDED(hr))
			{
				hr = handler->SetCurrentMediaType(type.Get());
			}
			if (FAILED(hr) && params.subtype != GUID_NULL)
			{
				Log::WriteHr(L"Setting requested video format; retrying automatic", hr);
				index = ChooseVideoFormat(m_formats, GUID_NULL, 0, 0, 0, 0);
				type.Reset();
				hr = handler->GetMediaTypeByIndex(m_formats[static_cast<size_t>(index)].typeIndex, &type);
				if (SUCCEEDED(hr))
				{
					hr = handler->SetCurrentMediaType(type.Get());
				}
			}
			if (FAILED(hr))
			{
				Log::WriteHr(L"IMFMediaTypeHandler::SetCurrentMediaType", hr);
				return hr;
			}
			chosen = m_formats[static_cast<size_t>(index)];

			hr = pd->SelectStream(i);
			if (FAILED(hr))
			{
				Log::WriteHr(L"SelectStream(video)", hr);
				return hr;
			}
			videoSelected = true;
		}
		else if (major == MFMediaType_Audio && !audioSelected && m_audioSource)
		{
			hr = pd->SelectStream(i);
			if (FAILED(hr))
			{
				Log::WriteHr(L"SelectStream(audio)", hr);
				continue;
			}
			audioSelected = true;
		}
		else
		{
			pd->DeselectStream(i);
		}
	}

	if (!videoSelected)
	{
		Log::Write(L"Device exposes no video stream");
		return MF_E_INVALIDSTREAMNUMBER;
	}
	m_hasAudio = audioSelected;
	return S_OK;
}

HRESULT CapturePlayer::BuildTopology(IMFPresentationDescriptor* pd, const PlayerOpenParams& params,
									 IMFTopology** topology)
{
	*topology = nullptr;
	ComPtr<IMFTopology> topo;
	HRESULT hr = MFCreateTopology(&topo);
	if (FAILED(hr))
	{
		Log::WriteHr(L"MFCreateTopology", hr);
		return hr;
	}

	// Keep everything on the GPU: DXVA end-to-end and hardware MFTs for any decoding.
	hr = topo->SetUINT32(MF_TOPOLOGY_DXVA_MODE, MFTOPOLOGY_DXVA_FULL);
	if (SUCCEEDED(hr))
	{
		hr = topo->SetUINT32(MF_TOPOLOGY_HARDWARE_MODE, MFTOPOLOGY_HWMODE_USE_HARDWARE);
	}
	if (SUCCEEDED(hr))
	{
		hr = topo->SetUINT32(MF_LOW_LATENCY, params.lowLatency ? TRUE : FALSE);
	}
	if (FAILED(hr))
	{
		Log::WriteHr(L"Setting topology attributes", hr);
		return hr;
	}

	DWORD count = 0;
	hr = pd->GetStreamDescriptorCount(&count);
	if (FAILED(hr))
	{
		return hr;
	}

	bool hasVideoBranch = false;
	for (DWORD i = 0; i < count; ++i)
	{
		BOOL selected = FALSE;
		ComPtr<IMFStreamDescriptor> sd;
		hr = pd->GetStreamDescriptorByIndex(i, &selected, &sd);
		if (FAILED(hr))
		{
			Log::WriteHr(L"GetStreamDescriptorByIndex", hr);
			return hr;
		}
		if (!selected)
		{
			continue;
		}

		ComPtr<IMFMediaTypeHandler> handler;
		GUID major = GUID_NULL;
		hr = sd->GetMediaTypeHandler(&handler);
		if (SUCCEEDED(hr))
		{
			hr = handler->GetMajorType(&major);
		}
		if (SUCCEEDED(hr))
		{
			hr = AddBranch(topo.Get(), pd, sd.Get(), major, params);
		}
		if (FAILED(hr))
		{
			if (major == MFMediaType_Audio)
			{
				// Audio is optional: keep video running if the audio branch cannot be built.
				Log::WriteHr(L"Building audio branch (continuing video-only)", hr);
				pd->DeselectStream(i);
				m_hasAudio = false;
				continue;
			}
			return hr;
		}
		hasVideoBranch = hasVideoBranch || major == MFMediaType_Video;
	}

	if (!hasVideoBranch)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	*topology = topo.Detach();
	return S_OK;
}

HRESULT CapturePlayer::AddBranch(IMFTopology* topology, IMFPresentationDescriptor* pd, IMFStreamDescriptor* sd,
								 const GUID& major, const PlayerOpenParams& params)
{
	ComPtr<IMFActivate> sink;
	HRESULT hr = S_OK;
	if (major == MFMediaType_Video)
	{
		hr = MFCreateVideoRendererActivate(m_videoWindow, &sink);   // EVR: Direct3D / DXVA presenter
		if (FAILED(hr))
		{
			Log::WriteHr(L"MFCreateVideoRendererActivate", hr);
			return hr;
		}
	}
	else if (major == MFMediaType_Audio)
	{
		hr = MFCreateAudioRendererActivate(&sink);
		if (FAILED(hr))
		{
			Log::WriteHr(L"MFCreateAudioRendererActivate", hr);
			return hr;
		}
		if (!params.audioOutputId.empty())
		{
			hr = sink->SetString(MF_AUDIO_RENDERER_ATTRIBUTE_ENDPOINT_ID, params.audioOutputId.c_str());
			if (FAILED(hr))
			{
				Log::WriteHr(L"Setting audio output endpoint", hr);
				return hr;
			}
		}
	}
	else
	{
		return MF_E_INVALIDMEDIATYPE;
	}

	ComPtr<IMFTopologyNode> sourceNode;
	hr = MFCreateTopologyNode(MF_TOPOLOGY_SOURCESTREAM_NODE, &sourceNode);
	if (SUCCEEDED(hr)) hr = sourceNode->SetUnknown(MF_TOPONODE_SOURCE, m_source.Get());
	if (SUCCEEDED(hr)) hr = sourceNode->SetUnknown(MF_TOPONODE_PRESENTATION_DESCRIPTOR, pd);
	if (SUCCEEDED(hr)) hr = sourceNode->SetUnknown(MF_TOPONODE_STREAM_DESCRIPTOR, sd);
	if (SUCCEEDED(hr)) hr = topology->AddNode(sourceNode.Get());
	if (FAILED(hr))
	{
		Log::WriteHr(L"Creating source node", hr);
		return hr;
	}

	// Video goes through the delay transform (source -> delay -> [decoder] -> EVR) so it can be held
	// back to meet late audio. Without it the video still plays, just without the delay.
	ComPtr<IMFTopologyNode> delayNode;
	if (major == MFMediaType_Video)
	{
		ComPtr<VideoDelayTransform> delay;
		HRESULT hrDelay = VideoDelayTransform::Create(MillisecondsToHns(params.videoDelayMs), &delay);
		if (SUCCEEDED(hrDelay)) hrDelay = MFCreateTopologyNode(MF_TOPOLOGY_TRANSFORM_NODE, &delayNode);
		if (SUCCEEDED(hrDelay)) hrDelay = delayNode->SetObject(static_cast<IMFTransform*>(delay.Get()));
		if (SUCCEEDED(hrDelay)) hrDelay = topology->AddNode(delayNode.Get());
		if (SUCCEEDED(hrDelay)) hrDelay = sourceNode->ConnectOutput(0, delayNode.Get(), 0);
		if (SUCCEEDED(hrDelay))
		{
			m_videoDelay = delay;
		}
		else
		{
			Log::WriteHr(L"Inserting video delay transform (continuing without it)", hrDelay);
			if (delayNode)
			{
				topology->RemoveNode(delayNode.Get());
				delayNode.Reset();
			}
		}
	}
	IMFTopologyNode* upstream = delayNode ? delayNode.Get() : sourceNode.Get();

	ComPtr<IMFTopologyNode> outputNode;
	hr = MFCreateTopologyNode(MF_TOPOLOGY_OUTPUT_NODE, &outputNode);
	if (SUCCEEDED(hr)) hr = outputNode->SetObject(sink.Get());
	if (SUCCEEDED(hr)) hr = outputNode->SetUINT32(MF_TOPONODE_STREAMID, 0);
	if (SUCCEEDED(hr)) hr = outputNode->SetUINT32(MF_TOPONODE_NOSHUTDOWN_ON_REMOVE, FALSE);
	if (SUCCEEDED(hr)) hr = topology->AddNode(outputNode.Get());
	if (SUCCEEDED(hr)) hr = upstream->ConnectOutput(0, outputNode.Get(), 0);
	if (FAILED(hr))
	{
		Log::WriteHr(L"Creating output node", hr);
		topology->RemoveNode(sourceNode.Get());
		if (delayNode)
		{
			topology->RemoveNode(delayNode.Get());
			m_videoDelay.Reset();
		}
		if (outputNode)
		{
			topology->RemoveNode(outputNode.Get());
		}
	}
	return hr;
}

HRESULT CapturePlayer::OnTopologyReady()
{
	HRESULT hr = MFGetService(m_session.Get(), MR_VIDEO_RENDER_SERVICE, IID_PPV_ARGS(&m_display));
	if (FAILED(hr))
	{
		Log::WriteHr(L"Getting IMFVideoDisplayControl", hr);
		m_display.Reset();
	}
	else
	{
		const HRESULT hrBorder = m_display->SetBorderColor(RGB(0, 0, 0));
		if (FAILED(hrBorder))
		{
			Log::WriteHr(L"IMFVideoDisplayControl::SetBorderColor", hrBorder);
		}
		ApplyLayout();
	}

	if (m_hasAudio)
	{
		hr = MFGetService(m_session.Get(), MR_POLICY_VOLUME_SERVICE, IID_PPV_ARGS(&m_volume));
		if (FAILED(hr))
		{
			Log::WriteHr(L"Getting IMFSimpleAudioVolume", hr);
			m_volume.Reset();
		}
		ApplyVolume();
	}

	PROPVARIANT start;
	PropVariantInit(&start);    // VT_EMPTY = start from the current (live) position
	hr = m_session->Start(&GUID_NULL, &start);
	PropVariantClear(&start);
	if (FAILED(hr))
	{
		Log::WriteHr(L"IMFMediaSession::Start", hr);
	}
	return hr;
}

PlayerEventResult CapturePlayer::HandleEvent(WPARAM wParam, LPARAM lParam)
{
	PlayerEventResult result;
	ComPtr<IMFMediaEvent> event;
	event.Attach(reinterpret_cast<IMFMediaEvent*>(wParam));
	if (!event || static_cast<UINT>(lParam) != m_generation || !m_session)
	{
		return result;  // stale event from a session that was already closed
	}

	MediaEventType type = MEUnknown;
	HRESULT status = S_OK;
	HRESULT hr = event->GetType(&type);
	if (SUCCEEDED(hr))
	{
		hr = event->GetStatus(&status);
	}
	if (FAILED(hr))
	{
		Log::WriteHr(L"Reading media event", hr);
		return result;
	}

	switch (type)
	{
	case MEVideoCaptureDeviceRemoved:
	case MEVideoCaptureDevicePreempted:
	case MECaptureAudioSessionDeviceRemoved:
	case MECaptureAudioSessionServerShutdown:
		Log::Write(L"Capture device lost (event %lu)", static_cast<unsigned long>(type));
		result.kind = PlayerEventResult::Kind::DeviceLost;
		result.hr = FAILED(status) ? status : MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED;
		return result;
	default:
		break;
	}

	if (FAILED(status))
	{
		Log::Write(L"Media event %lu failed: %ls", static_cast<unsigned long>(type), HResultToMessage(status).c_str());
		const bool lost = status == MF_E_VIDEO_RECORDING_DEVICE_INVALIDATED ||
						  status == MF_E_AUDIO_RECORDING_DEVICE_INVALIDATED ||
						  status == HRESULT_FROM_WIN32(ERROR_DEVICE_NOT_CONNECTED) ||
						  status == HRESULT_FROM_WIN32(ERROR_DEVICE_REMOVED);
		result.kind = lost ? PlayerEventResult::Kind::DeviceLost : PlayerEventResult::Kind::Failed;
		result.hr = status;
		m_running = false;
		return result;
	}

	switch (type)
	{
	case MESessionTopologyStatus:
	{
		UINT32 topoStatus = MF_TOPOSTATUS_INVALID;
		if (SUCCEEDED(event->GetUINT32(MF_EVENT_TOPOLOGY_STATUS, &topoStatus)) && topoStatus == MF_TOPOSTATUS_READY)
		{
			hr = OnTopologyReady();
			if (FAILED(hr))
			{
				result.kind = PlayerEventResult::Kind::Failed;
				result.hr = hr;
			}
		}
		break;
	}
	case MESessionStarted:
		m_running = true;
		Log::Write(L"Pipeline started");
		result.kind = PlayerEventResult::Kind::Started;
		break;
	case MESessionEnded:
	case MESessionStopped:
		m_running = false;
		Log::Write(L"Pipeline ended (event %lu)", static_cast<unsigned long>(type));
		result.kind = PlayerEventResult::Kind::Ended;
		break;
	default:
		break;
	}
	return result;
}

PlayerEventResult CapturePlayer::HandleQueueError(WPARAM wParam, LPARAM lParam)
{
	PlayerEventResult result;
	if (static_cast<UINT>(lParam) == m_generation && m_session)
	{
		m_running = false;
		result.kind = PlayerEventResult::Kind::Failed;
		result.hr = static_cast<HRESULT>(wParam);
	}
	return result;
}

void CapturePlayer::Close()
{
	m_display.Reset();
	m_volume.Reset();

	if (m_session)
	{
		const HRESULT hr = m_session->Close();
		if (SUCCEEDED(hr) && m_callback != nullptr && m_callback->ClosedEvent() != nullptr)
		{
			if (!WaitDispatchingSentMessages(m_callback->ClosedEvent(), kCloseTimeoutMs))
			{
				Log::Write(L"Timed out waiting for the Media Session to close");
			}
		}
		else if (FAILED(hr) && hr != MF_E_SHUTDOWN)
		{
			Log::WriteHr(L"IMFMediaSession::Close", hr);
		}
	}

	// Shut down sources before the session (aggregate first, then its children).
	ShutdownSource(m_source.Get(), L"Aggregate source shutdown");
	if (m_videoSource && m_videoSource != m_source)
	{
		ShutdownSource(m_videoSource.Get(), L"Video source shutdown");
	}
	ShutdownSource(m_audioSource.Get(), L"Audio source shutdown");

	if (m_session)
	{
		const HRESULT hr = m_session->Shutdown();
		if (FAILED(hr) && hr != MF_E_SHUTDOWN)
		{
			Log::WriteHr(L"IMFMediaSession::Shutdown", hr);
		}
		Log::Write(L"Pipeline closed");
	}

	m_session.Reset();
	m_videoDelay.Reset();
	m_source.Reset();
	m_videoSource.Reset();
	m_audioSource.Reset();
	if (m_callback != nullptr)
	{
		m_callback->Release();
		m_callback = nullptr;
	}

	m_formats.clear();
	m_hasAudio = false;
	m_running = false;
	SetRectEmpty(&m_videoRect);
	++m_generation;     // anything still queued for the old session is now stale
}

void CapturePlayer::SetLayout(const RECT& client, AspectMode aspect)
{
	m_client = client;
	m_aspect = aspect;
	ApplyLayout();
}

void CapturePlayer::ApplyLayout()
{
	if (!m_display || IsRectEmpty(&m_client))
	{
		return;
	}

	RECT dest = m_client;
	int numerator = 0;
	int denominator = 0;
	HRESULT hr = S_OK;
	if (m_aspect == AspectMode::Source)
	{
		hr = m_display->SetAspectRatioMode(MFVideoARMode_PreservePicture);
	}
	else
	{
		hr = m_display->SetAspectRatioMode(MFVideoARMode_None);
		if (AspectModeRatio(m_aspect, numerator, denominator))
		{
			dest = FitAspect(m_client, numerator, denominator);
		}
	}
	if (FAILED(hr))
	{
		Log::WriteHr(L"IMFVideoDisplayControl::SetAspectRatioMode", hr);
	}

	hr = m_display->SetVideoPosition(nullptr, &dest);
	if (FAILED(hr))
	{
		Log::WriteHr(L"IMFVideoDisplayControl::SetVideoPosition", hr);
		return;
	}
	m_videoRect = dest;
}

void CapturePlayer::SetVolume(int volume, bool muted)
{
	m_volumeLevel = volume < 0 ? 0 : (volume > 100 ? 100 : volume);
	m_muted = muted;
	ApplyVolume();
}

void CapturePlayer::SetVideoDelay(int delayMs)
{
	if (m_videoDelay)
	{
		m_videoDelay->SetDelay(MillisecondsToHns(delayMs < 0 ? 0 : delayMs));
	}
}

void CapturePlayer::ApplyVolume()
{
	if (!m_volume)
	{
		return;
	}
	HRESULT hr = m_volume->SetMasterVolume(static_cast<float>(m_volumeLevel) / 100.0f);
	if (FAILED(hr))
	{
		Log::WriteHr(L"IMFSimpleAudioVolume::SetMasterVolume", hr);
	}
	hr = m_volume->SetMute(m_muted ? TRUE : FALSE);
	if (FAILED(hr))
	{
		Log::WriteHr(L"IMFSimpleAudioVolume::SetMute", hr);
	}
}

void CapturePlayer::Repaint()
{
	if (m_display)
	{
		const HRESULT hr = m_display->RepaintVideo();
		if (FAILED(hr) && hr != MF_E_SHUTDOWN)
		{
			Log::WriteHr(L"IMFVideoDisplayControl::RepaintVideo", hr);
		}
	}
}

bool CapturePlayer::GetNativeVideoSize(SIZE& size, SIZE& aspect) const
{
	size = {};
	aspect = {};
	if (!m_display)
	{
		return false;
	}
	const HRESULT hr = m_display->GetNativeVideoSize(&size, &aspect);
	return SUCCEEDED(hr) && size.cx > 0 && size.cy > 0;
}
