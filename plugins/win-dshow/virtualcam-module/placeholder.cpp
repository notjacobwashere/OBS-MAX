#include <windows.h>
#include <shlwapi.h>
#include <string>
#include <new>
#include <gdiplus.h>
#include <stdint.h>
#include <vector>

using namespace Gdiplus;

extern HINSTANCE dll_inst;

namespace {

std::vector<uint8_t> convert_placeholder(const uint8_t *rgb_in, int width, int height)
{
	size_t size = width * height * 3;
	size_t linesize = width * 3;

	std::vector<uint8_t> yuv_out;
	yuv_out.resize(size);

	const uint8_t *in = rgb_in;
	const uint8_t *end = in + size;
	uint8_t *out = &yuv_out[0];

	while (in < end) {
		const int16_t b = *(in++);
		const int16_t g = *(in++);
		const int16_t r = *(in++);

		*(out++) = (uint8_t)(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
		*(out++) = (uint8_t)(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
		*(out++) = (uint8_t)(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
	}

	std::vector<uint8_t> nv12_out;
	nv12_out.resize(width * height * 3 / 2);

	in = &yuv_out[0];
	end = in + size;

	out = &nv12_out[0];
	uint8_t *chroma = out + width * height;

	while (in < end) {
		const uint8_t *in2 = in + linesize;
		const uint8_t *end2 = in2;
		uint8_t *out2 = out + width;

		while (in < end2) {
			int16_t u;
			int16_t v;

			*(out++) = *(in++);
			u = *(in++);
			v = *(in++);

			*(out++) = *(in++);
			u += *(in++);
			v += *(in++);

			*(out2++) = *(in2++);
			u += *(in2++);
			v += *(in2++);

			*(out2++) = *(in2++);
			u += *(in2++);
			v += *(in2++);

			*(chroma++) = (uint8_t)(u / 4);
			*(chroma++) = (uint8_t)(v / 4);
		}

		in = in2;
		out = out2;
	}

	return nv12_out;
}

void draw_logo(Graphics &g, int center)
{
	auto asset = FindResourceW(dll_inst, MAKEINTRESOURCEW(110), MAKEINTRESOURCEW(10));
	if (!asset)
		return;
	auto bytes = static_cast<const BYTE *>(LockResource(LoadResource(dll_inst, asset)));
	if (!bytes)
		return;
	IStream *stream = SHCreateMemStream(bytes, SizeofResource(dll_inst, asset));
	if (!stream)
		return;
	{
		Bitmap mark(stream);
		if (mark.GetLastStatus() == Ok) {
			g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
			g.SetPixelOffsetMode(PixelOffsetModeHalf);
			g.DrawImage(&mark, center - 76, 190, 152, 152);
		}
	}
	stream->Release();
}

std::vector<uint8_t> render_standby(unsigned number, int width, int height)
{
	Bitmap frame(width, height, PixelFormat24bppRGB);
	if (frame.GetLastStatus() != Ok)
		return {};
	{
		Graphics g(&frame);
		g.Clear(Color(255, 0, 0, 0));
		draw_logo(g, width / 2);
		g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
		StringFormat centered;
		centered.SetAlignment(StringAlignmentCenter);
		centered.SetLineAlignment(StringAlignmentCenter);
		const auto label = L"OBS MAX Camera " + std::to_wstring(number);
		FontFamily family(L"Segoe UI");
		Font heading(&family, 47.f, FontStyleBold, UnitPixel);
		Font caption(&family, 30.f, FontStyleRegular, UnitPixel);
		SolidBrush white(Color(255, 247, 248, 251));
		SolidBrush gray(Color(255, 179, 188, 203));
		g.DrawString(label.c_str(), -1, &heading, RectF(0.f, 365.f, float(width), 74.f), &centered, &white);
		g.DrawString(L"Standby", -1, &caption, RectF(0.f, 440.f, float(width), 52.f), &centered, &gray);
	}
	BitmapData pixels{};
	Rect bounds(0, 0, width, height);
	if (frame.LockBits(&bounds, ImageLockModeRead, PixelFormat24bppRGB, &pixels) != Ok)
		return {};
	std::vector<uint8_t> out;
	if (pixels.Stride == width * 3)
		out = convert_placeholder(static_cast<const uint8_t *>(pixels.Scan0), width, height);
	frame.UnlockBits(&pixels);
	return out;
}
} // namespace

std::vector<uint8_t> make_standby(unsigned number, int &cx, int &cy)
{
	GdiplusStartupInput si;
	ULONG_PTR token = 0;
	if (GdiplusStartup(&token, &si, nullptr) != Ok)
		return {};
	std::vector<uint8_t> image;
	cx = 1280;
	cy = 720;
	try {
		image = render_standby(number, cx, cy);
	} catch (const std::bad_alloc &) {
		// The filter can still send live video without a standby image.
	}
	GdiplusShutdown(token);
	return image;
}
