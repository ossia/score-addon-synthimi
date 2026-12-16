#pragma once

// Counts the allocations made while `g_watch` is set: every replaceable
// operator new and new[] (plain, aligned, nothrow), and on glibc malloc,
// calloc and realloc too, which a library may call directly. Included by
// one file of a test program: it replaces them for the whole program.

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>

#if defined(_WIN32)
#include <malloc.h>
#endif

// Under a sanitizer the allocator is the sanitizer's: it intercepts malloc and
// the others, and frees only what it allocated. Replacing malloc with glibc's
// __libc_malloc would hand it blocks it never saw (a crash in free, or glibc's
// "munmap_chunk(): invalid pointer"), so only operator new / delete are counted
// there, on top of the sanitizer's malloc.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) \
    || defined(__SANITIZE_HWADDRESS__)
#define ALLOCATION_COUNTER_SANITIZED 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) \
    || __has_feature(memory_sanitizer) || __has_feature(hwaddress_sanitizer)
#define ALLOCATION_COUNTER_SANITIZED 1
#endif
#endif

// malloc, calloc and realloc are counted too
#if defined(__GLIBC__) && !defined(ALLOCATION_COUNTER_SANITIZED)
#define ALLOCATION_COUNTER_COUNTS_MALLOC 1
#endif

namespace
{
std::atomic<bool> g_watch{false};
std::atomic<int> g_allocs{0};
//! Memory given back while watched: what a real-time thread must not do either
std::atomic<int> g_frees{0};

inline void countAllocation() noexcept
{
  if(g_watch.load(std::memory_order_relaxed))
    g_allocs.fetch_add(1, std::memory_order_relaxed);
}
inline void countFree(void* p) noexcept
{
  if(p && g_watch.load(std::memory_order_relaxed))
    g_frees.fetch_add(1, std::memory_order_relaxed);
}
}

#if defined(ALLOCATION_COUNTER_COUNTS_MALLOC)
// glibc's own entry points: malloc and the others below forward to them,
// operator new calls them directly, so that each allocation counts once
extern "C" void* __libc_malloc(std::size_t);
extern "C" void* __libc_calloc(std::size_t, std::size_t);
extern "C" void* __libc_realloc(void*, std::size_t);
extern "C" void* __libc_memalign(std::size_t, std::size_t);
extern "C" void __libc_free(void*);

extern "C" void* malloc(std::size_t n)
{
  countAllocation();
  return __libc_malloc(n);
}
extern "C" void* calloc(std::size_t n, std::size_t size)
{
  countAllocation();
  return __libc_calloc(n, size);
}
extern "C" void* realloc(void* p, std::size_t n)
{
  countAllocation();
  return __libc_realloc(p, n);
}
extern "C" void free(void* p)
{
  countFree(p);
  __libc_free(p);
}
#endif

namespace
{
inline void* counted(std::size_t n) noexcept
{
  countAllocation();
  n = n ? n : 1;
#if defined(ALLOCATION_COUNTER_COUNTS_MALLOC)
  return __libc_malloc(n);
#else
  return std::malloc(n);
#endif
}

inline void* counted(std::size_t n, std::align_val_t a) noexcept
{
  countAllocation();
  const auto align = static_cast<std::size_t>(a);
  n = n ? n : 1;
#if defined(ALLOCATION_COUNTER_COUNTS_MALLOC)
  return __libc_memalign(align, n);
#elif defined(_WIN32)
  return _aligned_malloc(n, align);
#else
  // aligned_alloc wants a multiple of the alignment
  return std::aligned_alloc(align, (n + align - 1) / align * align);
#endif
}

//! Where free is not replaced (sanitizers, other C libraries), operator
//! delete counts what it gives back; with glibc, free does
inline void released(void* p) noexcept
{
#if !defined(ALLOCATION_COUNTER_COUNTS_MALLOC)
  countFree(p);
#endif
  std::free(p);
}

inline void releaseAligned(void* p) noexcept
{
#if defined(_WIN32)
  countFree(p);
  _aligned_free(p);
#else
  released(p);
#endif
}
}

void* operator new(std::size_t n)
{
  if(void* p = counted(n))
    return p;
  throw std::bad_alloc{};
}
void* operator new[](std::size_t n)
{
  if(void* p = counted(n))
    return p;
  throw std::bad_alloc{};
}
void* operator new(std::size_t n, const std::nothrow_t&) noexcept
{
  return counted(n);
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept
{
  return counted(n);
}
void* operator new(std::size_t n, std::align_val_t a)
{
  if(void* p = counted(n, a))
    return p;
  throw std::bad_alloc{};
}
void* operator new[](std::size_t n, std::align_val_t a)
{
  if(void* p = counted(n, a))
    return p;
  throw std::bad_alloc{};
}
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept
{
  return counted(n, a);
}
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept
{
  return counted(n, a);
}

void operator delete(void* p) noexcept
{
  released(p);
}
void operator delete[](void* p) noexcept
{
  released(p);
}
void operator delete(void* p, std::size_t) noexcept
{
  released(p);
}
void operator delete[](void* p, std::size_t) noexcept
{
  released(p);
}
void operator delete(void* p, std::align_val_t) noexcept
{
  releaseAligned(p);
}
void operator delete[](void* p, std::align_val_t) noexcept
{
  releaseAligned(p);
}
void operator delete(void* p, std::size_t, std::align_val_t) noexcept
{
  releaseAligned(p);
}
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept
{
  releaseAligned(p);
}
void operator delete(void* p, const std::nothrow_t&) noexcept
{
  released(p);
}
void operator delete[](void* p, const std::nothrow_t&) noexcept
{
  released(p);
}
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept
{
  releaseAligned(p);
}
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept
{
  releaseAligned(p);
}
