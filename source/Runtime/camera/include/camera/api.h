#pragma once

#ifndef RUZINO_NAMESPACE_OPEN_SCOPE
#define RUZINO_NAMESPACE_OPEN_SCOPE  namespace Ruzino {
#define RUZINO_NAMESPACE_CLOSE_SCOPE }
#endif

#if defined(_MSC_VER)
#define CAMERA_EXPORT   __declspec(dllexport)
#define CAMERA_IMPORT   __declspec(dllimport)
#define CAMERA_NOINLINE __declspec(noinline)
#define CAMERA_INLINE   __forceinline
#else
#define CAMERA_EXPORT __attribute__((visibility("default")))
#define CAMERA_IMPORT
#define CAMERA_NOINLINE __attribute__((noinline))
#define CAMERA_INLINE   __attribute__((always_inline)) inline
#endif

#if BUILD_CAMERA_MODULE
#define CAMERA_API    CAMERA_EXPORT
#define CAMERA_EXTERN extern
#else
#define CAMERA_API CAMERA_IMPORT
#if defined(_MSC_VER)
#define CAMERA_EXTERN
#else
#define CAMERA_EXTERN extern
#endif
#endif
