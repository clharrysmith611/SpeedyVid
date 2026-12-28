#pragma once

#include <windows.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>
#include <deque>
#include <mutex>

constexpr LONGLONG MillisecondsToHns(int ms) { return static_cast<LONGLONG>(ms) * 10000; }

// Pass-through video transform that holds frames back by an adjustable delay so the picture can be
// lined up with audio that reaches the speakers late. A frame is released once the stream has moved
// on by the delay, and its timestamp is shifted by the same amount so the renderer shows it on time.
// Queued frames are copied into private memory so the capture driver's small buffer pool never runs dry.
class VideoDelayTransform final : public IMFTransform
{
public:
	static HRESULT Create(LONGLONG delayHns, VideoDelayTransform** transform);

	// Thread-safe; takes effect immediately on a running pipeline.
	void SetDelay(LONGLONG delayHns);

	// IUnknown
	STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override;
	STDMETHODIMP_(ULONG) AddRef() override;
	STDMETHODIMP_(ULONG) Release() override;

	// IMFTransform
	STDMETHODIMP GetStreamLimits(DWORD* inputMinimum, DWORD* inputMaximum, DWORD* outputMinimum,
								 DWORD* outputMaximum) override;
	STDMETHODIMP GetStreamCount(DWORD* inputStreams, DWORD* outputStreams) override;
	STDMETHODIMP GetStreamIDs(DWORD inputIdArraySize, DWORD* inputIds, DWORD outputIdArraySize,
							  DWORD* outputIds) override;
	STDMETHODIMP GetInputStreamInfo(DWORD inputStreamId, MFT_INPUT_STREAM_INFO* streamInfo) override;
	STDMETHODIMP GetOutputStreamInfo(DWORD outputStreamId, MFT_OUTPUT_STREAM_INFO* streamInfo) override;
	STDMETHODIMP GetAttributes(IMFAttributes** attributes) override;
	STDMETHODIMP GetInputStreamAttributes(DWORD inputStreamId, IMFAttributes** attributes) override;
	STDMETHODIMP GetOutputStreamAttributes(DWORD outputStreamId, IMFAttributes** attributes) override;
	STDMETHODIMP DeleteInputStream(DWORD streamId) override;
	STDMETHODIMP AddInputStreams(DWORD streams, DWORD* streamIds) override;
	STDMETHODIMP GetInputAvailableType(DWORD inputStreamId, DWORD typeIndex, IMFMediaType** type) override;
	STDMETHODIMP GetOutputAvailableType(DWORD outputStreamId, DWORD typeIndex, IMFMediaType** type) override;
	STDMETHODIMP SetInputType(DWORD inputStreamId, IMFMediaType* type, DWORD flags) override;
	STDMETHODIMP SetOutputType(DWORD outputStreamId, IMFMediaType* type, DWORD flags) override;
	STDMETHODIMP GetInputCurrentType(DWORD inputStreamId, IMFMediaType** type) override;
	STDMETHODIMP GetOutputCurrentType(DWORD outputStreamId, IMFMediaType** type) override;
	STDMETHODIMP GetInputStatus(DWORD inputStreamId, DWORD* flags) override;
	STDMETHODIMP GetOutputStatus(DWORD* flags) override;
	STDMETHODIMP SetOutputBounds(LONGLONG lowerBound, LONGLONG upperBound) override;
	STDMETHODIMP ProcessEvent(DWORD inputStreamId, IMFMediaEvent* event) override;
	STDMETHODIMP ProcessMessage(MFT_MESSAGE_TYPE message, ULONG_PTR param) override;
	STDMETHODIMP ProcessInput(DWORD inputStreamId, IMFSample* sample, DWORD flags) override;
	STDMETHODIMP ProcessOutput(DWORD flags, DWORD outputBufferCount, MFT_OUTPUT_DATA_BUFFER* outputSamples,
							   DWORD* status) override;

private:
	struct Entry
	{
		Microsoft::WRL::ComPtr<IMFSample> sample;
		LONGLONG time = 0;
		bool hasTime = false;
		bool forceDue = false;      // timeline restarted: release without waiting
	};

	VideoDelayTransform() = default;
	~VideoDelayTransform() = default;

	HRESULT SetType(bool input, DWORD streamId, IMFMediaType* type, DWORD flags);
	bool IsDue(const Entry& entry) const;
	bool IsStale(const Entry& entry) const;
	void ClearQueue();

	LONG m_refCount = 1;
	mutable std::mutex m_lock;
	Microsoft::WRL::ComPtr<IMFAttributes> m_attributes;
	Microsoft::WRL::ComPtr<IMFMediaType> m_inputType;
	Microsoft::WRL::ComPtr<IMFMediaType> m_outputType;
	std::deque<Entry> m_queue;
	LONGLONG m_delay = 0;           // 100-ns units
	LONGLONG m_latest = 0;          // newest input timestamp
	bool m_hasLatest = false;
	LONGLONG m_halfFrame = 0;       // rounds the release point to the nearest frame
	bool m_draining = false;
	bool m_copyFailureLogged = false;
};
