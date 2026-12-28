#include "framework.h"
#include "VideoDelay.h"
#include "Log.h"

#include <mfapi.h>
#include <mferror.h>
#include <new>

using Microsoft::WRL::ComPtr;

namespace
{
	// Hard cap on queued frames in case a device produces timestamps that never advance.
	constexpr size_t kMaxQueuedFrames = 300;
	// After the delay is shortened, frames this far past due are skipped instead of shown late.
	constexpr LONGLONG kStaleHns = 100 * 10000;

	HRESULT CopySample(IMFSample* source, IMFSample** copy)
	{
		*copy = nullptr;
		DWORD length = 0;
		HRESULT hr = source->GetTotalLength(&length);
		ComPtr<IMFMediaBuffer> buffer;
		if (SUCCEEDED(hr))
		{
			hr = MFCreateMemoryBuffer(length > 0 ? length : 1, &buffer);
		}
		if (SUCCEEDED(hr))
		{
			hr = source->CopyToBuffer(buffer.Get());
		}

		ComPtr<IMFSample> sample;
		if (SUCCEEDED(hr))
		{
			hr = MFCreateSample(&sample);
		}
		if (SUCCEEDED(hr))
		{
			hr = source->CopyAllItems(sample.Get());
		}
		if (SUCCEEDED(hr))
		{
			hr = sample->AddBuffer(buffer.Get());
		}
		LONGLONG value = 0;
		if (SUCCEEDED(hr) && SUCCEEDED(source->GetSampleTime(&value)))
		{
			hr = sample->SetSampleTime(value);
		}
		if (SUCCEEDED(hr) && SUCCEEDED(source->GetSampleDuration(&value)))
		{
			hr = sample->SetSampleDuration(value);
		}
		DWORD sampleFlags = 0;
		if (SUCCEEDED(hr) && SUCCEEDED(source->GetSampleFlags(&sampleFlags)))
		{
			hr = sample->SetSampleFlags(sampleFlags);
		}
		if (SUCCEEDED(hr))
		{
			*copy = sample.Detach();
		}
		return hr;
	}

	HRESULT CloneType(IMFMediaType* source, IMFMediaType** clone)
	{
		*clone = nullptr;
		ComPtr<IMFMediaType> type;
		HRESULT hr = MFCreateMediaType(&type);
		if (SUCCEEDED(hr))
		{
			hr = source->CopyAllItems(type.Get());
		}
		if (SUCCEEDED(hr))
		{
			*clone = type.Detach();
		}
		return hr;
	}

	bool SameFormat(IMFMediaType* a, IMFMediaType* b)
	{
		constexpr DWORD kRequired = MF_MEDIATYPE_EQUAL_MAJOR_TYPES | MF_MEDIATYPE_EQUAL_FORMAT_TYPES |
									MF_MEDIATYPE_EQUAL_FORMAT_DATA;
		DWORD flags = 0;
		const HRESULT hr = a->IsEqual(b, &flags);
		return hr == S_OK || (SUCCEEDED(hr) && (flags & kRequired) == kRequired);
	}
}

HRESULT VideoDelayTransform::Create(LONGLONG delayHns, VideoDelayTransform** transform)
{
	if (transform == nullptr)
	{
		return E_POINTER;
	}
	*transform = nullptr;
	auto* instance = new (std::nothrow) VideoDelayTransform();
	if (instance == nullptr)
	{
		return E_OUTOFMEMORY;
	}
	const HRESULT hr = MFCreateAttributes(&instance->m_attributes, 1);
	if (FAILED(hr))
	{
		instance->Release();
		return hr;
	}
	instance->SetDelay(delayHns);
	*transform = instance;
	return S_OK;
}

void VideoDelayTransform::SetDelay(LONGLONG delayHns)
{
	std::lock_guard<std::mutex> lock(m_lock);
	m_delay = delayHns > 0 ? delayHns : 0;
}

STDMETHODIMP VideoDelayTransform::QueryInterface(REFIID riid, void** ppv)
{
	if (ppv == nullptr)
	{
		return E_POINTER;
	}
	if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFTransform))
	{
		*ppv = static_cast<IMFTransform*>(this);
		AddRef();
		return S_OK;
	}
	*ppv = nullptr;
	return E_NOINTERFACE;
}

STDMETHODIMP_(ULONG) VideoDelayTransform::AddRef()
{
	return static_cast<ULONG>(InterlockedIncrement(&m_refCount));
}

STDMETHODIMP_(ULONG) VideoDelayTransform::Release()
{
	const LONG count = InterlockedDecrement(&m_refCount);
	if (count == 0)
	{
		delete this;
	}
	return static_cast<ULONG>(count);
}

STDMETHODIMP VideoDelayTransform::GetStreamLimits(DWORD* inputMinimum, DWORD* inputMaximum, DWORD* outputMinimum,
												  DWORD* outputMaximum)
{
	if (inputMinimum == nullptr || inputMaximum == nullptr || outputMinimum == nullptr || outputMaximum == nullptr)
	{
		return E_POINTER;
	}
	*inputMinimum = *inputMaximum = *outputMinimum = *outputMaximum = 1;
	return S_OK;
}

STDMETHODIMP VideoDelayTransform::GetStreamCount(DWORD* inputStreams, DWORD* outputStreams)
{
	if (inputStreams == nullptr || outputStreams == nullptr)
	{
		return E_POINTER;
	}
	*inputStreams = *outputStreams = 1;
	return S_OK;
}

STDMETHODIMP VideoDelayTransform::GetStreamIDs(DWORD, DWORD*, DWORD, DWORD*)
{
	return E_NOTIMPL;   // fixed streams numbered from zero
}

STDMETHODIMP VideoDelayTransform::GetInputStreamInfo(DWORD inputStreamId, MFT_INPUT_STREAM_INFO* streamInfo)
{
	if (streamInfo == nullptr)
	{
		return E_POINTER;
	}
	if (inputStreamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	*streamInfo = {};
	streamInfo->dwFlags = MFT_INPUT_STREAM_WHOLE_SAMPLES;
	return S_OK;
}

STDMETHODIMP VideoDelayTransform::GetOutputStreamInfo(DWORD outputStreamId, MFT_OUTPUT_STREAM_INFO* streamInfo)
{
	if (streamInfo == nullptr)
	{
		return E_POINTER;
	}
	if (outputStreamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	*streamInfo = {};
	streamInfo->dwFlags = MFT_OUTPUT_STREAM_WHOLE_SAMPLES | MFT_OUTPUT_STREAM_PROVIDES_SAMPLES;
	return S_OK;
}

STDMETHODIMP VideoDelayTransform::GetAttributes(IMFAttributes** attributes)
{
	if (attributes == nullptr)
	{
		return E_POINTER;
	}
	return m_attributes.CopyTo(attributes);
}

STDMETHODIMP VideoDelayTransform::GetInputStreamAttributes(DWORD, IMFAttributes**)
{
	return E_NOTIMPL;
}

STDMETHODIMP VideoDelayTransform::GetOutputStreamAttributes(DWORD, IMFAttributes**)
{
	return E_NOTIMPL;
}

STDMETHODIMP VideoDelayTransform::DeleteInputStream(DWORD)
{
	return E_NOTIMPL;
}

STDMETHODIMP VideoDelayTransform::AddInputStreams(DWORD, DWORD*)
{
	return E_NOTIMPL;
}

STDMETHODIMP VideoDelayTransform::GetInputAvailableType(DWORD inputStreamId, DWORD typeIndex, IMFMediaType** type)
{
	if (type == nullptr)
	{
		return E_POINTER;
	}
	*type = nullptr;
	if (inputStreamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	std::lock_guard<std::mutex> lock(m_lock);
	// Any video format is accepted; once the output is fixed the input must match it.
	if (!m_outputType || typeIndex > 0)
	{
		return MF_E_NO_MORE_TYPES;
	}
	return CloneType(m_outputType.Get(), type);
}

STDMETHODIMP VideoDelayTransform::GetOutputAvailableType(DWORD outputStreamId, DWORD typeIndex, IMFMediaType** type)
{
	if (type == nullptr)
	{
		return E_POINTER;
	}
	*type = nullptr;
	if (outputStreamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	std::lock_guard<std::mutex> lock(m_lock);
	if (!m_inputType)
	{
		return MF_E_TRANSFORM_TYPE_NOT_SET;
	}
	if (typeIndex > 0)
	{
		return MF_E_NO_MORE_TYPES;
	}
	return CloneType(m_inputType.Get(), type);
}

HRESULT VideoDelayTransform::SetType(bool input, DWORD streamId, IMFMediaType* type, DWORD flags)
{
	if (streamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	if ((flags & ~static_cast<DWORD>(MFT_SET_TYPE_TEST_ONLY)) != 0)
	{
		return E_INVALIDARG;
	}

	std::lock_guard<std::mutex> lock(m_lock);
	if (!m_queue.empty())
	{
		return MF_E_TRANSFORM_CANNOT_CHANGE_MEDIATYPE_WHILE_PROCESSING;
	}
	if (type != nullptr)
	{
		GUID major = GUID_NULL;
		if (FAILED(type->GetMajorType(&major)) || major != MFMediaType_Video)
		{
			return MF_E_INVALIDMEDIATYPE;
		}
		const ComPtr<IMFMediaType>& other = input ? m_outputType : m_inputType;
		if (other && !SameFormat(type, other.Get()))
		{
			return MF_E_INVALIDMEDIATYPE;
		}
	}
	if ((flags & MFT_SET_TYPE_TEST_ONLY) == 0)
	{
		(input ? m_inputType : m_outputType) = type;
	}
	return S_OK;
}

STDMETHODIMP VideoDelayTransform::SetInputType(DWORD inputStreamId, IMFMediaType* type, DWORD flags)
{
	return SetType(true, inputStreamId, type, flags);
}

STDMETHODIMP VideoDelayTransform::SetOutputType(DWORD outputStreamId, IMFMediaType* type, DWORD flags)
{
	return SetType(false, outputStreamId, type, flags);
}

STDMETHODIMP VideoDelayTransform::GetInputCurrentType(DWORD inputStreamId, IMFMediaType** type)
{
	if (type == nullptr)
	{
		return E_POINTER;
	}
	*type = nullptr;
	if (inputStreamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	std::lock_guard<std::mutex> lock(m_lock);
	return m_inputType ? m_inputType.CopyTo(type) : MF_E_TRANSFORM_TYPE_NOT_SET;
}

STDMETHODIMP VideoDelayTransform::GetOutputCurrentType(DWORD outputStreamId, IMFMediaType** type)
{
	if (type == nullptr)
	{
		return E_POINTER;
	}
	*type = nullptr;
	if (outputStreamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	std::lock_guard<std::mutex> lock(m_lock);
	return m_outputType ? m_outputType.CopyTo(type) : MF_E_TRANSFORM_TYPE_NOT_SET;
}

STDMETHODIMP VideoDelayTransform::GetInputStatus(DWORD inputStreamId, DWORD* flags)
{
	if (flags == nullptr)
	{
		return E_POINTER;
	}
	if (inputStreamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	std::lock_guard<std::mutex> lock(m_lock);
	if (!m_inputType || !m_outputType)
	{
		return MF_E_TRANSFORM_TYPE_NOT_SET;
	}
	*flags = MFT_INPUT_STATUS_ACCEPT_DATA;
	return S_OK;
}

STDMETHODIMP VideoDelayTransform::GetOutputStatus(DWORD* flags)
{
	if (flags == nullptr)
	{
		return E_POINTER;
	}
	std::lock_guard<std::mutex> lock(m_lock);
	if (!m_inputType || !m_outputType)
	{
		return MF_E_TRANSFORM_TYPE_NOT_SET;
	}
	*flags = (!m_queue.empty() && IsDue(m_queue.front())) ? MFT_OUTPUT_STATUS_SAMPLE_READY : 0;
	return S_OK;
}

STDMETHODIMP VideoDelayTransform::SetOutputBounds(LONGLONG, LONGLONG)
{
	return E_NOTIMPL;
}

STDMETHODIMP VideoDelayTransform::ProcessEvent(DWORD, IMFMediaEvent*)
{
	return E_NOTIMPL;
}

STDMETHODIMP VideoDelayTransform::ProcessMessage(MFT_MESSAGE_TYPE message, ULONG_PTR)
{
	std::lock_guard<std::mutex> lock(m_lock);
	switch (message)
	{
	case MFT_MESSAGE_COMMAND_FLUSH:
		ClearQueue();
		return S_OK;
	case MFT_MESSAGE_COMMAND_DRAIN:
		m_draining = true;
		return S_OK;
	case MFT_MESSAGE_SET_D3D_MANAGER:
		return E_NOTIMPL;   // works on system-memory copies only
	default:
		return S_OK;
	}
}

STDMETHODIMP VideoDelayTransform::ProcessInput(DWORD inputStreamId, IMFSample* sample, DWORD flags)
{
	if (sample == nullptr)
	{
		return E_POINTER;
	}
	if (inputStreamId != 0)
	{
		return MF_E_INVALIDSTREAMNUMBER;
	}
	if (flags != 0)
	{
		return E_INVALIDARG;
	}

	std::lock_guard<std::mutex> lock(m_lock);
	if (!m_inputType || !m_outputType)
	{
		return MF_E_TRANSFORM_TYPE_NOT_SET;
	}

	Entry entry;
	entry.hasTime = SUCCEEDED(sample->GetSampleTime(&entry.time));
	LONGLONG duration = 0;
	if (SUCCEEDED(sample->GetSampleDuration(&duration)) && duration > 0)
	{
		m_halfFrame = duration / 2;
	}
	if (entry.hasTime)
	{
		if (m_hasLatest && entry.time < m_latest)
		{
			for (Entry& queued : m_queue)
			{
				queued.forceDue = true;
			}
		}
		m_latest = entry.time;
		m_hasLatest = true;
	}

	if (m_delay > 0)
	{
		const HRESULT hr = CopySample(sample, &entry.sample);
		if (FAILED(hr))
		{
			// Holding the source's own sample still works, it just risks starving the device.
			if (!m_copyFailureLogged)
			{
				Log::WriteHr(L"Copying delayed video frame", hr);
				m_copyFailureLogged = true;
			}
			entry.sample = sample;
		}
	}
	else
	{
		entry.sample = sample;
	}
	m_queue.push_back(std::move(entry));
	return S_OK;
}

STDMETHODIMP VideoDelayTransform::ProcessOutput(DWORD flags, DWORD outputBufferCount,
												MFT_OUTPUT_DATA_BUFFER* outputSamples, DWORD* status)
{
	UNREFERENCED_PARAMETER(flags);
	if (outputSamples == nullptr || status == nullptr)
	{
		return E_POINTER;
	}
	if (outputBufferCount != 1 || outputSamples[0].pSample != nullptr)
	{
		return E_INVALIDARG;
	}
	*status = 0;
	outputSamples[0].dwStatus = 0;
	outputSamples[0].pEvents = nullptr;

	std::lock_guard<std::mutex> lock(m_lock);
	if (!m_inputType || !m_outputType)
	{
		return MF_E_TRANSFORM_TYPE_NOT_SET;
	}
	if (m_queue.empty() || !IsDue(m_queue.front()))
	{
		if (m_queue.empty())
		{
			m_draining = false;
		}
		return MF_E_TRANSFORM_NEED_MORE_INPUT;
	}

	while (m_queue.size() > 1 && IsStale(m_queue.front()) && IsDue(m_queue[1]))
	{
		m_queue.pop_front();
	}

	Entry entry = std::move(m_queue.front());
	m_queue.pop_front();
	if (entry.hasTime && m_delay > 0)
	{
		const HRESULT hr = entry.sample->SetSampleTime(entry.time + m_delay);
		if (FAILED(hr))
		{
			return hr;
		}
	}

	outputSamples[0].pSample = entry.sample.Detach();
	if (!m_queue.empty() && IsDue(m_queue.front()))
	{
		outputSamples[0].dwStatus = MFT_OUTPUT_DATA_BUFFER_INCOMPLETE;
	}
	return S_OK;
}

bool VideoDelayTransform::IsDue(const Entry& entry) const
{
	if (entry.forceDue || m_draining || !entry.hasTime || !m_hasLatest || m_queue.size() > kMaxQueuedFrames)
	{
		return true;
	}
	return m_latest - entry.time + m_halfFrame >= m_delay;
}

bool VideoDelayTransform::IsStale(const Entry& entry) const
{
	return entry.hasTime && !entry.forceDue && !m_draining && m_hasLatest &&
		   m_latest - entry.time >= m_delay + kStaleHns;
}

void VideoDelayTransform::ClearQueue()
{
	m_queue.clear();
	m_hasLatest = false;
	m_draining = false;
}
