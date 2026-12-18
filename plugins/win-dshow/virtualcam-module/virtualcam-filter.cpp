#include "virtualcam-filter.hpp"
#include "sleepto.h"

#include <max-camera-id.hpp>
#include <strsafe.h>
#include <inttypes.h>
#include <vector>

using namespace DShow;

extern std::vector<uint8_t> make_standby(unsigned number, int &cx, int &cy);
extern volatile long locks;

/* ========================================================================= */

video_queue_t *VCamFilter::OpenQueue() const
{
	const auto key = L"Software\\Classes\\CLSID\\" + MaxCameraId::guidString(cameraId);
	DWORD generation = 0, bytes = sizeof(generation);
	if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"OBSMaxGeneration", RRF_RT_REG_DWORD, nullptr,
			 &generation, &bytes) != ERROR_SUCCESS)
		generation = 0;
	return generation ? video_queue_open_named(MaxCameraId::queueName(cameraId, generation).c_str()) : nullptr;
}

VCamFilter::VCamFilter(const GUID &id) : OutputFilter(), cameraId(id)
{
	os_atomic_inc_long(&locks);
	AddRef();

	thread_start = CreateEvent(nullptr, true, false, nullptr);
	thread_stop = CreateEvent(nullptr, true, false, nullptr);

	format = VideoFormat::NV12;

	placeholder.scaled_data = nullptr;

	/* ---------------------------------------- */
	/* detect if this filter is within obs      */

	wchar_t file[MAX_PATH];
	if (!GetModuleFileNameW(nullptr, file, MAX_PATH)) {
		file[0] = 0;
	}

#ifdef _WIN64
	const wchar_t *obs_process = L"obs64.exe";
#else
	const wchar_t *obs_process = L"obs32.exe";
#endif

	in_obs = wcsstr(file, obs_process) || wcsstr(file, L"obs-max.exe");

	/* ---------------------------------------- */
	/* add last/current obs res/interval        */

	uint32_t new_obs_cx = 1280;
	uint32_t new_obs_cy = 720;
	uint64_t new_obs_interval = 10000000ULL / 30;

	// Device pickers can ask for supported formats before video starts.
	// Publish the same native size for idle and live states so the receiving
	// app does not cache 16:9 for a multi-monitor or portrait profile.
	const std::wstring key = L"Software\\Classes\\CLSID\\" + MaxCameraId::guidString(id);
	auto readValue = [&](const wchar_t *name) -> DWORD {
		DWORD value = 0, size = sizeof(value);
		if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &size) !=
		    ERROR_SUCCESS)
			return 0;
		return value;
	};
	const DWORD width = readValue(L"OBSMaxWidth");
	const DWORD height = readValue(L"OBSMaxHeight");
	const DWORD interval = readValue(L"OBSMaxInterval");
	if (width >= 32 && width <= 16384 && height >= 32 && height <= 16384 && !(width & 3) && !(height & 1) &&
	    interval >= 10000000 / 240 && interval <= 10000000) {
		new_obs_cx = width;
		new_obs_cy = height;
		new_obs_interval = interval;
	}

	vq = OpenQueue();
	if (vq) {
		if (video_queue_state(vq) == SHARED_QUEUE_STATE_READY)
			video_queue_get_info(vq, &new_obs_cx, &new_obs_cy, &new_obs_interval);
		video_queue_close(vq);
		vq = nullptr;
	}

	if (new_obs_cx != obs_cx || new_obs_cy != obs_cy || new_obs_interval != obs_interval) {
		AddVideoFormat(VideoFormat::NV12, new_obs_cx, new_obs_cy, new_obs_interval);
		AddVideoFormat(VideoFormat::I420, new_obs_cx, new_obs_cy, new_obs_interval);
		AddVideoFormat(VideoFormat::YUY2, new_obs_cx, new_obs_cy, new_obs_interval);
		SetVideoFormat(VideoFormat::NV12, new_obs_cx, new_obs_cy, new_obs_interval);

		obs_cx = new_obs_cx;
		obs_cy = new_obs_cy;
		obs_interval = new_obs_interval;
	}

	/* ---------------------------------------- */

	th = std::thread([this] { Thread(); });
}

VCamFilter::~VCamFilter()
{
	SetEvent(thread_stop);
	if (th.joinable()) {
		th.join();
	}
	video_queue_close(vq);

	if (placeholder.scaled_data) {
		free(placeholder.scaled_data);
	}

	os_atomic_dec_long(&locks);
}

const wchar_t *VCamFilter::FilterName() const
{
	return L"VCamFilter";
}

STDMETHODIMP VCamFilter::Pause()
{
	HRESULT hr;

	hr = OutputFilter::Pause();
	if (FAILED(hr)) {
		return hr;
	}

	os_atomic_set_bool(&active, true);
	SetEvent(thread_start);
	return S_OK;
}

STDMETHODIMP VCamFilter::Run(REFERENCE_TIME tStart)
{
	// DirectShow schedules samples in graph stream time, not machine uptime.
	// Map the graph clock to our pacing clock. With no sync source the
	// first sample belongs at zero. A graph can also resume after Pause.
	const uint64_t localNow = gettime_100ns();
	const uint64_t graphNow = GetTime();
	uint64_t epoch = localNow;
	if (clock && tStart > 0) {
		if (graphNow > uint64_t(tStart)) {
			const uint64_t elapsed = graphNow - uint64_t(tStart);
			epoch = elapsed < localNow ? localNow - elapsed : localNow;
		} else {
			epoch += uint64_t(tStart) - graphNow;
		}
	}
	streamStart.store(epoch);
	os_atomic_set_bool(&active, true);
	SetEvent(thread_start);
	return OutputFilter::Run(tStart);
}

STDMETHODIMP VCamFilter::Stop()
{
	os_atomic_set_bool(&active, false);
	streamStart.store(0);
	return OutputFilter::Stop();
}

inline uint64_t VCamFilter::GetTime()
{
	if (!!clock) {
		REFERENCE_TIME rt;
		HRESULT hr = clock->GetTime(&rt);
		if (SUCCEEDED(hr)) {
			return (uint64_t)rt;
		}
	}

	return gettime_100ns();
}

void VCamFilter::Thread()
{
	HANDLE h[2] = {thread_start, thread_stop};
	DWORD ret = WaitForMultipleObjects(2, h, false, INFINITE);
	if (ret != WAIT_OBJECT_0) {
		return;
	}

	uint64_t cur_time = gettime_100ns();

	obs_cx = (uint32_t)GetCX();
	obs_cy = (uint32_t)GetCY();
	obs_interval = (uint64_t)GetInterval();
	filter_cx = obs_cx;
	filter_cy = obs_cy;

	/* ---------------------------------------- */
	/* load placeholder image                   */

	// One private standby image per connected filter. No preview pixels
	// are used to build it. The last byte identifies this camera number.
	auto standby = make_standby(cameraId.Data4[7], placeholder.cx, placeholder.cy);
	placeholder.source_data = standby.empty() ? nullptr : standby.data();

	/* Created dynamically based on output resolution changes */
	placeholder.scaled_data = nullptr;

	nv12_scale_init(&scaler, TARGET_FORMAT_NV12, obs_cx, obs_cy, obs_cx, obs_cy);
	if (placeholder.source_data)
		nv12_scale_init(&placeholder.scaler, TARGET_FORMAT_NV12, obs_cx, obs_cy, placeholder.cx, placeholder.cy);

	UpdatePlaceholder();

	while (!stopped()) {
		if (os_atomic_load_bool(&active)) {
			const uint64_t start = streamStart.load();
			Frame(start && cur_time > start ? cur_time - start : 0);
		}
		// Pace the receiver at the rate negotiated with the application,
		// even if the OBS producer is sending faster or slower frames.
		const uint64_t interval = GetInterval() > 0 ? uint64_t(GetInterval()) : 10000000ULL / 30;
		cur_time += interval;
		const uint64_t now = gettime_100ns();
		if (cur_time < now)
			cur_time += ((now - cur_time + interval - 1) / interval) * interval;
		sleepto_100ns(cur_time);
	}
}

void VCamFilter::Frame(uint64_t ts)
{
	uint32_t new_obs_cx = obs_cx;
	uint32_t new_obs_cy = obs_cy;
	uint64_t new_obs_interval = obs_interval;

	/* cx, cy and interval are the resolution and frame rate of the
	   virtual camera _source_, ie OBS' output. Do not confuse cx / cy
	   with GetCX() / GetCY() / GetInterval() which return the virtualcam
	   filter output! */

	if (!vq) {
		vq = OpenQueue();
	}

	enum queue_state state = video_queue_state(vq);
	if (state != prev_state || state == SHARED_QUEUE_STATE_STOPPING) {
		if (state == SHARED_QUEUE_STATE_READY) {
			/* The virtualcam output from OBS has started, get
			   the actual cx / cy of the data stream */
			video_queue_get_info(vq, &new_obs_cx, &new_obs_cy, &new_obs_interval);
		} else if (state == SHARED_QUEUE_STATE_STOPPING) {
			video_queue_close(vq);
			vq = nullptr;
		}

		prev_state = state;
	}

	uint32_t new_filter_cx = (uint32_t)GetCX();
	uint32_t new_filter_cy = (uint32_t)GetCY();

	if (state != SHARED_QUEUE_STATE_READY) {
		/* Virtualcam output not yet started, assume it's
		   the same resolution as the filter output */
		new_obs_cx = new_filter_cx;
		new_obs_cy = new_filter_cy;
		new_obs_interval = GetInterval();
	}

	if (new_obs_cx != obs_cx || new_obs_cy != obs_cy || new_obs_interval != obs_interval) {
		/* The res / FPS of the video coming from OBS has
		   changed, update parameters as needed */
		if (in_obs) {
			/* If the vcam is being used inside obs, adjust
			   the format we present to match */
			SetVideoFormat(GetVideoFormat(), new_obs_cx, new_obs_cy, new_obs_interval);

			/* Update the new filter size immediately since we
			   know it just changed above */
			new_filter_cx = new_obs_cx;
			new_filter_cy = new_obs_cy;
		}

		/* Re-initialize the main scaler to use the new resolution */
		nv12_scale_init(&scaler, scaler.format, new_filter_cx, new_filter_cy, new_obs_cx, new_obs_cy);

		obs_cx = new_obs_cx;
		obs_cy = new_obs_cy;
		obs_interval = new_obs_interval;
		filter_cx = new_filter_cx;
		filter_cy = new_filter_cy;

		UpdatePlaceholder();

	} else if (new_filter_cx != filter_cx || new_filter_cy != filter_cy) {
		filter_cx = new_filter_cx;
		filter_cy = new_filter_cy;

		/* Re-initialize the main scaler to use the new resolution */
		nv12_scale_init(&scaler, scaler.format, new_filter_cx, new_filter_cy, new_obs_cx, new_obs_cy);

		UpdatePlaceholder();
	}

	VideoFormat current_format = GetVideoFormat();

	if (current_format != format) {
		/* The output format changed, update the scalers */
		if (current_format == VideoFormat::I420) {
			scaler.format = placeholder.scaler.format = TARGET_FORMAT_I420;
		} else if (current_format == VideoFormat::YUY2) {
			scaler.format = placeholder.scaler.format = TARGET_FORMAT_YUY2;
		} else {
			scaler.format = placeholder.scaler.format = TARGET_FORMAT_NV12;
		}

		format = current_format;

		UpdatePlaceholder();
	}

	/* Actual output */
	uint8_t *ptr;
	if (LockSampleData(&ptr)) {
		if (state == SHARED_QUEUE_STATE_READY) {
			ShowOBSFrame(ptr);
		} else {
			ShowDefaultFrame(ptr);
		}

		const uint64_t interval = GetInterval() > 0 ? uint64_t(GetInterval()) : 10000000ULL / 30;
		UnlockSampleData(ts, ts + interval);
	}
}

void VCamFilter::ShowOBSFrame(uint8_t *ptr)
{
	uint64_t temp;
	if (!video_queue_read(vq, &scaler, ptr, &temp)) {
		video_queue_close(vq);
		vq = nullptr;
		prev_state = SHARED_QUEUE_STATE_INVALID;
		ShowDefaultFrame(ptr);
	}
}

void VCamFilter::ShowDefaultFrame(uint8_t *ptr)
{
	if (placeholder.scaled_data) {
		memcpy(ptr, placeholder.scaled_data, GetOutputBufferSize());
	} else {
		memset(ptr, 127, GetOutputBufferSize());
	}
}

/* Called when the output resolution or format has changed to re-scale
   the placeholder graphic into the placeholder.scaled_data buffer. */
void VCamFilter::UpdatePlaceholder(void)
{
	if (!placeholder.source_data) {
		return;
	}

	if (placeholder.scaled_data) {
		free(placeholder.scaled_data);
	}

	placeholder.scaled_data = (uint8_t *)malloc(GetOutputBufferSize());
	if (!placeholder.scaled_data) {
		return;
	}

	if (placeholder.cx == GetCX() && placeholder.cy == GetCY() && placeholder.scaler.format == TARGET_FORMAT_NV12) {
		/* No scaling necessary if it matches exactly */
		memcpy(placeholder.scaled_data, placeholder.source_data, GetOutputBufferSize());
	} else {
		nv12_scale_init(&placeholder.scaler, placeholder.scaler.format, GetCX(), GetCY(), placeholder.cx,
				placeholder.cy);
		nv12_do_scale_fit(&placeholder.scaler, placeholder.scaled_data, placeholder.source_data);
	}
}

/* Calculate the size of the output buffer based on the filter's
   resolution and format */
const int VCamFilter::GetOutputBufferSize(void)
{
	int bits = VFormatBits(format);
	return int(uint64_t(GetCX()) * GetCY() * bits / 8);
}
