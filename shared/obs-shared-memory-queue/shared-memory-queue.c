#include <windows.h>
#include "shared-memory-queue.h"
#include "../obs-tiny-nv12-scale/tiny-nv12-scale.h"

#define VIDEO_NAME L"OBSVirtualCamVideo"
#define MAX_QUEUE_CLOCK 0x4D415831U

enum queue_type {
	SHARED_QUEUE_TYPE_VIDEO,
};

struct queue_header {
	volatile uint32_t write_idx;
	volatile uint32_t read_idx;
	volatile uint32_t state;

	uint32_t offsets[3];

	uint32_t type;

	uint32_t cx;
	uint32_t cy;
	uint64_t interval;

	// Use two previously reserved words for MAX queues only. The standard
	// OBS writer and readers keep the exact same header layout.
	uint32_t clock_tag;
	volatile uint32_t last_frame_ms;
	uint32_t reserved[6];
};

struct video_queue {
	HANDLE handle;
	bool ready_to_read;
	struct queue_header *header;
	uint64_t *ts[3];
	uint8_t *frame[3];
	long last_inc;
	int dup_counter;
	bool is_writer;
};

#define ALIGN_SIZE(size, align) size = (((size) + (align - 1)) & (~(align - 1)))
#define FRAME_HEADER_SIZE 32

video_queue_t *video_queue_create(uint32_t cx, uint32_t cy, uint64_t interval)
{
	return video_queue_create_named(VIDEO_NAME, cx, cy, interval);
}

video_queue_t *video_queue_create_named(const wchar_t *name, uint32_t cx, uint32_t cy, uint64_t interval)
{
	if (!name || !cx || !cy || ((cx | cy) & 1) || cx > 16384 || cy > 16384 || !interval)
		return NULL;

	struct video_queue vq = {0};
	struct video_queue *pvq;
	DWORD frame_size = cx * cy * 3 / 2;
	uint32_t offset_frame[3];
	DWORD size;

	size = sizeof(struct queue_header);

	ALIGN_SIZE(size, 32);

	offset_frame[0] = size;
	size += frame_size + FRAME_HEADER_SIZE;
	ALIGN_SIZE(size, 32);

	offset_frame[1] = size;
	size += frame_size + FRAME_HEADER_SIZE;
	ALIGN_SIZE(size, 32);

	offset_frame[2] = size;
	size += frame_size + FRAME_HEADER_SIZE;
	ALIGN_SIZE(size, 32);

	struct queue_header header = {0};

	header.state = SHARED_QUEUE_STATE_STARTING;
	header.cx = cx;
	header.cy = cy;
	header.interval = interval;
	if (wcscmp(name, VIDEO_NAME) != 0) {
		header.clock_tag = MAX_QUEUE_CLOCK;
		header.last_frame_ms = GetTickCount();
	}
	vq.is_writer = true;

	for (size_t i = 0; i < 3; i++) {
		uint32_t off = offset_frame[i];
		header.offsets[i] = off;
	}

	/* Only one producer can own this camera. Check the creation result
	 * atomically, including when two applications start concurrently. */
	vq.handle = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, size, name);
	if (!vq.handle) {
		return NULL;
	}
	if (GetLastError() == ERROR_ALREADY_EXISTS) {
		CloseHandle(vq.handle);
		return NULL;
	}

	vq.header = (struct queue_header *)MapViewOfFile(vq.handle, FILE_MAP_ALL_ACCESS, 0, 0, 0);
	if (!vq.header) {
		CloseHandle(vq.handle);
		return NULL;
	}
	memcpy(vq.header, &header, sizeof(header));

	for (size_t i = 0; i < 3; i++) {
		uint32_t off = offset_frame[i];
		vq.ts[i] = (uint64_t *)(((uint8_t *)vq.header) + off);
		vq.frame[i] = ((uint8_t *)vq.header) + off + FRAME_HEADER_SIZE;
	}
	pvq = malloc(sizeof(vq));
	if (!pvq) {
		UnmapViewOfFile(vq.header);
		CloseHandle(vq.handle);
		return NULL;
	}
	memcpy(pvq, &vq, sizeof(vq));
	return pvq;
}

video_queue_t *video_queue_open()
{
	return video_queue_open_named(VIDEO_NAME);
}

video_queue_t *video_queue_open_named(const wchar_t *name)
{
	struct video_queue vq = {0};

	vq.handle = OpenFileMappingW(FILE_MAP_READ, false, name);
	if (!vq.handle) {
		return NULL;
	}

	vq.header = (struct queue_header *)MapViewOfFile(vq.handle, FILE_MAP_READ, 0, 0, 0);
	if (!vq.header) {
		CloseHandle(vq.handle);
		return NULL;
	}

	struct video_queue *pvq = malloc(sizeof(vq));
	if (!pvq) {
		UnmapViewOfFile(vq.header);
		CloseHandle(vq.handle);
		return NULL;
	}
	memcpy(pvq, &vq, sizeof(vq));
	return pvq;
}

void video_queue_close(video_queue_t *vq)
{
	if (!vq) {
		return;
	}
	if (vq->is_writer) {
		vq->header->state = SHARED_QUEUE_STATE_STOPPING;
	}

	UnmapViewOfFile(vq->header);
	CloseHandle(vq->handle);
	free(vq);
}

void video_queue_get_info(video_queue_t *vq, uint32_t *cx, uint32_t *cy, uint64_t *interval)
{
	struct queue_header *qh = vq->header;
	*cx = qh->cx;
	*cy = qh->cy;
	*interval = qh->interval;
}

#define get_idx(inc) ((unsigned long)inc % 3)

void video_queue_write(video_queue_t *vq, uint8_t **data, uint32_t *linesize, uint64_t timestamp)
{
	struct queue_header *qh = vq->header;
	long inc = ++qh->write_idx;

	unsigned long idx = get_idx(inc);
	const size_t width = qh->cx;
	if (!data[0] || !data[1] || linesize[0] < width || linesize[1] < width)
		return;
	*vq->ts[idx] = timestamp;
	uint8_t *dst = vq->frame[idx];
	for (size_t plane = 0; plane < 2; plane++) {
		const size_t rows = qh->cy >> plane;
		if (linesize[plane] == width) {
			memcpy(dst, data[plane], rows * width);
			dst += rows * width;
		} else {
			for (size_t y = 0; y < rows; y++) {
				memcpy(dst, data[plane] + y * linesize[plane], width);
				dst += width;
			}
		}
	}

	if (qh->clock_tag == MAX_QUEUE_CLOCK)
		qh->last_frame_ms = GetTickCount();
	MemoryBarrier();
	qh->read_idx = inc;
	qh->state = SHARED_QUEUE_STATE_READY;
}

enum queue_state video_queue_state(video_queue_t *vq)
{
	if (!vq) {
		return SHARED_QUEUE_STATE_INVALID;
	}

	enum queue_state state = (enum queue_state)vq->header->state;
	// A crashed writer cannot mark the mapping as stopped. Multiple
	// consumers can keep that mapping alive indefinitely. Never replay
	// the last image from such a mapping. Unsigned subtraction wraps.
	if (vq->header->clock_tag == MAX_QUEUE_CLOCK) {
		const uint32_t last = vq->header->last_frame_ms;
		if ((uint32_t)(GetTickCount() - last) > 2500U)
			return SHARED_QUEUE_STATE_STOPPING;
	}
	if (!vq->ready_to_read && state == SHARED_QUEUE_STATE_READY) {
		MEMORY_BASIC_INFORMATION region;
		const uint32_t cx = vq->header->cx;
		const uint32_t cy = vq->header->cy;
		if (!cx || !cy || ((cx | cy) & 1) || cx > 16384 || cy > 16384 || !vq->header->interval ||
		    !VirtualQuery(vq->header, &region, sizeof(region)))
			return SHARED_QUEUE_STATE_STOPPING;
		size_t size = (size_t)cx * cy * 3 / 2;
		for (size_t i = 0; i < 3; i++) {
			size_t off = vq->header->offsets[i];
			if (off < sizeof(struct queue_header) || off > region.RegionSize ||
			    FRAME_HEADER_SIZE + size > region.RegionSize - off)
				return SHARED_QUEUE_STATE_STOPPING;
			vq->ts[i] = (uint64_t *)(((uint8_t *)vq->header) + off);
			vq->frame[i] = ((uint8_t *)vq->header) + off + FRAME_HEADER_SIZE;
		}
		vq->ready_to_read = true;
	}

	return state;
}

bool video_queue_read(video_queue_t *vq, nv12_scale_t *scale, void *dst, uint64_t *ts)
{
	struct queue_header *qh = vq->header;
	long inc = qh->read_idx;

	if (qh->state == SHARED_QUEUE_STATE_STOPPING) {
		return false;
	}

	if (inc == vq->last_inc && qh->clock_tag != MAX_QUEUE_CLOCK) {
		if (++vq->dup_counter == 10) {
			return false;
		}
	} else {
		vq->dup_counter = 0;
		vq->last_inc = inc;
	}

	unsigned long idx = get_idx(inc);

	*ts = *vq->ts[idx];

	if (scale->src_cx != (int)qh->cx || scale->src_cy != (int)qh->cy)
		return false;
	nv12_do_scale_fit(scale, dst, vq->frame[idx]);
	return true;
}
