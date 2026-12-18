// SPDX-License-Identifier: GPL-2.0-or-later
#include <tiny-nv12-scale.h>
#include <algorithm>
#include <cstdio>
#include <vector>
#include <utility>

// Verify neutral bars and all three chroma layouts in fixed-size readers.
int main()
{
	const std::pair<int, int> sizes[] = {{640, 360}, {480, 360}, {3440, 1440}, {2768, 480}, {240, 640},
					      {32, 32}, {194, 84}, {1600, 32}, {32, 1600}, {2, 2}};
	int n = 0;
	for (const auto &[sw, sh] : sizes) {
		const int input = sw * sh;
		std::vector<uint8_t> src(input * 3 / 2);
		for (int i = 0; i < input; ++i)
			src[i] = uint8_t(16 + i % 220);
		for (int i = input; i < int(src.size()); i += 2) {
			src[i] = uint8_t(16 + i % 225);
			src[i+1] = uint8_t(240 - i % 225);
		}
		for (const auto &[dw, dh] : sizes) {
			for (auto fmt : {TARGET_FORMAT_NV12, TARGET_FORMAT_I420, TARGET_FORMAT_YUY2}) {
				const bool packed = fmt == TARGET_FORMAT_YUY2;
				const int plane = dw * dh;
				const int len = packed ? plane * 2 : plane * 3 / 2;
				std::vector<uint8_t> buffer(len + 128, 13);
				nv12_scale_t scale{};
				nv12_scale_init(&scale, fmt, dw, dh, sw, sh);
				auto *dst = buffer.data() + 64;
				nv12_do_scale_fit(&scale, dst, src.data());
				for (int i = 0; i < 64; i++)
					if (buffer[i] != 13 || dst[len+i] != 13)
						return 1;
				int w = std::max(2, std::min(dw, (sw * dh / sh) & ~1));
				int h = std::max(2, std::min(dh, (sh * dw / sw) & ~1));
				const int l = ((dw-w)/2)&~1, t = ((dh-h)/2)&~1;
				for (int y = 0; y < dh; ++y) {
					for (int x = 0; x < dw; x += 2) {
						const bool active = x >= l && x < l+w && y >= t && y < t+h;
						const int i = y * dw + x, j = ((y/2)*dw + x)/2;
						const int y0 = packed ? dst[i*2] : dst[i];
						const int y1 = packed ? dst[i*2+2] : dst[i+1];
						const int u = packed ? dst[i*2+1] : dst[plane+(fmt == TARGET_FORMAT_I420 ? j : j*2)];
						const int v = packed ? dst[i*2+3] : dst[plane+(fmt == TARGET_FORMAT_I420 ? plane/4+j : j*2+1)];
						const int sx = active ? (x - l) * sw / w : 0;
						const int sx1 = active ? (x + 1 - l) * sw / w : 0;
						const int sy = active ? (y - t) * sh / h : 0;
						const int chroma = input + ((y - t) / 2 * sh / h) * sw + (sx & ~1);
						if (y0 != (active ? src[sy * sw + sx] : 16) ||
						    y1 != (active ? src[sy * sw + sx1] : 16) ||
						    u != (active ? src[chroma] : 128) || v != (active ? src[chroma + 1] : 128))
							return 2;
					}
				}
				++n;
			}
		}
	}
	std::printf("PASS %d cases for native, wide, portrait and fixed NV12, I420, YUY2 receivers (%zu bit)\n", n, sizeof(void*)*8);
}
