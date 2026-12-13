// SPDX-License-Identifier: GPL-2.0-or-later
// An independent Windows DirectShow client. Intentionally opens only the
// two OBS MAX synthetic test devices, and never a default webcam.
#include <windows.h>
#include <dshow.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
constexpr CLSID GrabberClass = {0xc1f400a0, 0x3f08, 0x11d3, {0x9f,0x0b,0x00,0x60,0x08,0x03,0x9e,0x37}};
constexpr CLSID SinkClass = {0xc1f400a4, 0x3f08, 0x11d3, {0x9f,0x0b,0x00,0x60,0x08,0x03,0x9e,0x37}};
struct __declspec(uuid("6B652FFF-11FE-4FCE-92AD-0266B5D7C78F")) Grabber : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long *, long *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample **) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetCallback(IUnknown *, long) = 0;
};

static void check(HRESULT result, const char *what)
{
	if (FAILED(result)) {
		std::fprintf(stderr, "Failed %s (0x%08lx)\n", what, (unsigned long)result);
		throw result;
	}
}

static ComPtr<IBaseFilter> findDevice(const std::wstring &name)
{
	ComPtr<ICreateDevEnum> devices;
	check(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&devices)), "enumerator");
	ComPtr<IEnumMoniker> list;
	check(devices->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &list, 0), "list");
	ComPtr<IMoniker> moniker;
	while (list && list->Next(1, moniker.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
		ComPtr<IPropertyBag> props;
		if (FAILED(moniker->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&props))))
			continue;
		VARIANT label{};
		bool match = SUCCEEDED(props->Read(L"FriendlyName", &label, nullptr)) &&
			     label.vt == VT_BSTR && name == label.bstrVal;
		VariantClear(&label);
		if (!match)
			continue;
		VARIANT clsid{};
		match = SUCCEEDED(props->Read(L"CLSID", &clsid, nullptr)) && clsid.vt == VT_BSTR &&
			_wcsnicmp(clsid.bstrVal, L"{8E26B17A-38A6-", 15) == 0;
		std::wstring path = match ? std::wstring(L"OBSMaxCamera-") + clsid.bstrVal : std::wstring();
		VariantClear(&clsid);
		if (!match)
			continue;
		VARIANT devicePath{};
		check(props->Read(L"DevicePath", &devicePath, nullptr), "stable camera path");
		match = devicePath.vt == VT_BSTR && path == devicePath.bstrVal;
		VariantClear(&devicePath);
		if (!match)
			check(E_FAIL, "wrong camera identity");
		ComPtr<IBaseFilter> camera;
		check(moniker->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&camera)), "camera activation");
		return camera;
	}
	check(E_FAIL, "named OBS MAX camera");
	return {};
}

static ComPtr<IPin> pin(IBaseFilter *filter, PIN_DIRECTION wanted)
{
	ComPtr<IEnumPins> pins;
	check(filter->EnumPins(&pins), "enumerate pins");
	ComPtr<IPin> candidate;
	while (pins->Next(1, candidate.ReleaseAndGetAddressOf(), nullptr) == S_OK) {
		PIN_DIRECTION direction{};
		if (SUCCEEDED(candidate->QueryDirection(&direction)) && direction == wanted)
			return candidate;
	}
	check(E_FAIL, "pin");
	return {};
}

static int run(const std::wstring &name, unsigned count)
{
	auto camera = findDevice(name);
	ComPtr<IAMStreamConfig> formats;
	check(pin(camera.Get(), PINDIR_OUTPUT).As(&formats), "stream config");
	int available = 0, bytes = 0;
	check(formats->GetNumberOfCapabilities(&available, &bytes), "formats");
	if (available < 3 || bytes != sizeof(VIDEO_STREAM_CONFIG_CAPS))
		check(E_FAIL, "formats missing");
	for (int i = 0; i < available; ++i) {
		VIDEO_STREAM_CONFIG_CAPS caps{};
		AM_MEDIA_TYPE *format = nullptr;
		check(formats->GetStreamCaps(i, &format, reinterpret_cast<BYTE *>(&caps)), "format description");
		if (!format || format->majortype != MEDIATYPE_Video || format->formattype != FORMAT_VideoInfo ||
		    format->cbFormat < sizeof(VIDEOINFOHEADER) || !format->pbFormat || caps.MinFrameInterval <= 0)
			check(E_FAIL, "invalid DirectShow video capability");
		CoTaskMemFree(format->pbFormat);
		if (format->pUnk)
			format->pUnk->Release();
		CoTaskMemFree(format);
	}
	ComPtr<IGraphBuilder> graph;
	check(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&graph)), "graph");
	ComPtr<IBaseFilter> grabFilter, renderer;
	check(CoCreateInstance(GrabberClass, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&grabFilter)), "sample grabber");
	check(CoCreateInstance(SinkClass, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&renderer)), "null renderer");
	ComPtr<Grabber> grab;
	check(grabFilter.As(&grab), "sample interface");
	AM_MEDIA_TYPE desired{};
	desired.majortype = MEDIATYPE_Video;
	desired.subtype = MEDIASUBTYPE_NV12;
	desired.formattype = FORMAT_VideoInfo;
	check(grab->SetMediaType(&desired), "NV12 format");
	check(grab->SetBufferSamples(TRUE), "enable buffering");
	check(graph->AddFilter(camera.Get(), L"OBS MAX Camera"), "add camera");
	check(graph->AddFilter(grabFilter.Get(), L"Probe"), "add probe");
	check(graph->AddFilter(renderer.Get(), L"Sink"), "add renderer");
	check(graph->ConnectDirect(pin(camera.Get(), PINDIR_OUTPUT).Get(), pin(grabFilter.Get(), PINDIR_INPUT).Get(), nullptr), "connect camera");
	check(graph->ConnectDirect(pin(grabFilter.Get(), PINDIR_OUTPUT).Get(), pin(renderer.Get(), PINDIR_INPUT).Get(), nullptr), "connect sink");
	AM_MEDIA_TYPE type{};
	check(grab->GetConnectedMediaType(&type), "video format");
	if (!type.pbFormat || type.cbFormat < sizeof(VIDEOINFOHEADER) || type.subtype != MEDIASUBTYPE_NV12)
		check(E_FAIL, "negotiated type");
	const auto &header = reinterpret_cast<VIDEOINFOHEADER *>(type.pbFormat)->bmiHeader;
	long width = header.biWidth, height = std::abs(header.biHeight);
	CoTaskMemFree(type.pbFormat);
	if (type.pUnk)
		type.pUnk->Release();
	ComPtr<IMediaControl> control;
	check(graph.As(&control), "media control");
	check(control->Run(), "media start");
	unsigned delivered = 0;
	for (unsigned attempt = 0; attempt < count + 100 && delivered < count; ++attempt) {
		Sleep(50);
		long bytes = 0;
		if (FAILED(grab->GetCurrentBuffer(&bytes, nullptr)) || bytes <= 0)
			continue;
		std::vector<long> buffer((bytes+3)/4);
		if (FAILED(grab->GetCurrentBuffer(&bytes, buffer.data())))
			continue;
		if (width < 2 || height < 2 || bytes < width*height*3/2)
			check(E_FAIL, "frame dimensions");
		const auto *data = reinterpret_cast<const unsigned char *>(buffer.data());
		size_t idx = width * height / 2 + width/2;
		size_t uv = width * height + width * (height / 4) + width / 2;
		std::printf("%d %ld %ld %u %u %u\n", int(sizeof(void *)*8), width, height,
			    unsigned(data[idx]), unsigned(data[uv]), unsigned(data[uv+1]));
		std::fflush(stdout);
		++delivered;
	}
	control->Stop();
	return delivered == count ? 0 : 3;
}

int wmain(int argc, wchar_t **argv)
{
	if (argc < 2)
		return 2;
	std::wstring name = argv[1];
	if (name != L"OBS MAX - QA-0cd2 Camera 1" && name != L"OBS MAX - QA-0cd2 Camera 2")
		return 2;
	if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)))
		return 3;
	int result = 1;
	try {
		result = run(name, argc > 2 ? _wtoi(argv[2]) : 5);
	} catch (HRESULT) {
		result = 4;
	}
	CoUninitialize();
	return result;
}
