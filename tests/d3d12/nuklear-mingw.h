/* The demo uses the Windows SDK C macros with an explicit destination
 * for a struct return. Zig's MinGW headers use a one-argument macro for
 * the same COM slot. Keep the sample's calls and shader blobs untouched. */
#pragma once
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <initguid.h>
#include <dxgi1_6.h>
#include <d3d12.h>
#undef ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart
#define ID3D12DescriptorHeap_GetCPUDescriptorHandleForHeapStart(d, p) \
    (d)->lpVtbl->GetCPUDescriptorHandleForHeapStart((d), (p))
#undef ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart
#define ID3D12DescriptorHeap_GetGPUDescriptorHandleForHeapStart(d, p) \
    (d)->lpVtbl->GetGPUDescriptorHandleForHeapStart((d), (p))
