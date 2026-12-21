// gxcore C++ wrapper (optional, header-only): RAII owners over the C API. Same threading rules as the C modules.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include "gxcore/gxcore.h"

namespace gxc {

// move-only owner of a C handle with a destroy function
template <typename T, void (*Destroy)(T *)>
class Handle {
public:
	Handle() = default;
	explicit Handle(T *p) : p_(p) {}
	~Handle() { reset(); }
	Handle(const Handle &) = delete;
	Handle &operator=(const Handle &) = delete;
	Handle(Handle &&o) noexcept : p_(std::exchange(o.p_, nullptr)) {}
	Handle &operator=(Handle &&o) noexcept {
		if (this != &o) {
			reset();
			p_ = std::exchange(o.p_, nullptr);
		}
		return *this;
	}
	void reset(T *p = nullptr) {
		if (p_)
			Destroy(p_);
		p_ = p;
	}
	T *get() const { return p_; }
	explicit operator bool() const { return p_ != nullptr; }

private:
	T *p_ = nullptr;
};

class PageMap {
public:
	PageMap(uint32_t base, uint32_t bytes, uint32_t pageShift = 12) { ok_ = gxc_pagemap_init(&m_, base, bytes, pageShift) != 0; }
	~PageMap() { if (ok_) gxc_pagemap_free(&m_); }
	PageMap(const PageMap &) = delete;
	PageMap &operator=(const PageMap &) = delete;
	bool ok() const { return ok_; }
	void Mark(uint32_t addr, uint32_t bytes) { gxc_pagemap_mark(&m_, addr, bytes); }
	int NextDirty(uint32_t from) const { return gxc_pagemap_next_dirty(&m_, from); }
	uint32_t Take(uint32_t page) { return gxc_pagemap_take(&m_, page); }
	gxc_pagemap *c() { return &m_; }

private:
	gxc_pagemap m_{};
	bool ok_ = false;
};

class Census {
public:
	Census(const char *guest, const char *dump, uint32_t setCap = 0) { ok_ = gxc_census_init(&c_, guest, dump, setCap) != 0; }
	~Census() { if (ok_) gxc_census_free(&c_); }
	Census(const Census &) = delete;
	Census &operator=(const Census &) = delete;
	gxc_census *operator->() { return &c_; }
	int Key(gxc_census_set s, uint64_t key) { return gxc_census_key(&c_, s, key); }
	void Frame() { gxc_census_frame(&c_); }
	std::string Line() const { char b[512]; gxc_census_line(&c_, b, sizeof b); return b; }
	std::string LineD67() const { char b[256]; gxc_census_line_d67(&c_, b, sizeof b); return b; }

private:
	gxc_census c_{};
	bool ok_ = false;
};

class Stream {
public:
	Stream(uint32_t bytes, uint32_t segments, const gxc_fence_ops *ops = nullptr) {
		ok_ = gxc_stream_init(&s_, nullptr, bytes, segments, ops) != 0;
	}
	~Stream() { if (ok_) gxc_stream_free(&s_); }
	Stream(const Stream &) = delete;
	Stream &operator=(const Stream &) = delete;
	bool ok() const { return ok_; }
	template <typename T = uint8_t>
	T *Alloc(uint32_t bytes, uint32_t align = 4) { return static_cast<T *>(gxc_stream_alloc(&s_, bytes, align)); }
	void *PutSwapped32(const void *src, uint32_t bytes) { return gxc_stream_put_swapped32(&s_, src, bytes); }
	const gxc_stream_stats &Stats() const { return s_.st; }
	gxc_stream *c() { return &s_; }

private:
	gxc_stream s_{};
	bool ok_ = false;
};

#if !defined(GXC_BACKEND_NONE)
using Tex = Handle<gxc_tex, gxc_tex_destroy>;
using Prog = Handle<gxc_prog, gxc_prog_destroy>;
using FrameTimer = Handle<gxc_frame_timer, gxc_frame_timer_destroy>;

class GpuTimer {
public:
	GpuTimer() { ok_ = gxc_gpu_timer_init(&t_) != 0; }
	~GpuTimer() { gxc_gpu_timer_free(&t_); }
	GpuTimer(const GpuTimer &) = delete;
	GpuTimer &operator=(const GpuTimer &) = delete;
	bool ok() const { return ok_; }
	void Begin() { gxc_gpu_timer_begin(&t_); }
	void End() { gxc_gpu_timer_end(&t_); }
	double Us() { return gxc_gpu_timer_us(&t_); }

private:
	gxc_gpu_timer t_{};
	bool ok_ = false;
};
#endif

}  // namespace gxc
