// MP4 读写：Media Foundation 的 SinkWriter 编码 H.264，SourceReader 解码回来抽帧出 GIF
#include "rec_internal.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <algorithm>
#include <cstring>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")

static LONG g_mfRef = 0;

bool MfStartupOnce()
{
    if (InterlockedIncrement(&g_mfRef) > 1) return true;
    HRESULT hr = MFStartup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) {
        InterlockedDecrement(&g_mfRef);
        LogF("mf: startup FAILED 0x%08X", (unsigned)hr);
        return false;
    }
    return true;
}

void MfShutdown()
{
    if (g_mfRef > 0 && InterlockedDecrement(&g_mfRef) == 0) MFShutdown();
}

bool MfHasH264Encoder()
{
    if (!MfStartupOnce()) return false;

    MFT_REGISTER_TYPE_INFO out{ MFMediaType_Video, MFVideoFormat_H264 };
    IMFActivate** acts = nullptr;
    UINT32 n = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER,
                           MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT |
                           MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_TRANSCODE_ONLY,
                           nullptr, &out, &acts, &n);
    bool ok = SUCCEEDED(hr) && n > 0;
    for (UINT32 i = 0; i < n; ++i) acts[i]->Release();
    if (acts) CoTaskMemFree(acts);
    LogF("mf: h264 encoder %s (%u)", ok ? "ok" : "MISSING", n);
    return ok;
}

// ---------------- 写 MP4 ----------------

bool VideoWriter::Open(const wchar_t* path, int w, int h, int fps, int bitrate)
{
    Close();
    if (!MfStartupOnce()) return false;

    w_ = w & ~1;  // H.264 要求偶数尺寸
    h_ = h & ~1;
    fps_ = fps > 0 ? fps : 30;
    if (w_ < 16 || h_ < 16) return false;

    IMFMediaType* outType = nullptr;
    if (FAILED(MFCreateMediaType(&outType))) return false;
    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    outType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    outType->SetUINT32(MF_MT_AVG_BITRATE, (UINT32)bitrate);
    outType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(outType, MF_MT_FRAME_SIZE, (UINT32)w_, (UINT32)h_);
    MFSetAttributeRatio(outType, MF_MT_FRAME_RATE, (UINT32)fps_, 1);
    MFSetAttributeRatio(outType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    IMFSinkWriter* sw = nullptr;
    HRESULT hr = MFCreateSinkWriterFromURL(path, nullptr, nullptr, &sw);
    if (SUCCEEDED(hr)) hr = sw->AddStream(outType, (DWORD*)&stream_);
    outType->Release();
    if (FAILED(hr)) {
        LogF("mp4: AddStream FAILED 0x%08X", (unsigned)hr);
        if (sw) sw->Release();
        return false;
    }

    IMFMediaType* inType = nullptr;
    hr = MFCreateMediaType(&inType);
    if (SUCCEEDED(hr)) {
        inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(inType, MF_MT_FRAME_SIZE, (UINT32)w_, (UINT32)h_);
        MFSetAttributeRatio(inType, MF_MT_FRAME_RATE, (UINT32)fps_, 1);
        MFSetAttributeRatio(inType, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = sw->SetInputMediaType((DWORD)(INT_PTR)stream_, inType, nullptr);
    }
    if (inType) inType->Release();

    if (SUCCEEDED(hr)) hr = sw->BeginWriting();
    if (FAILED(hr)) {
        LogF("mp4: BeginWriting FAILED 0x%08X", (unsigned)hr);
        sw->Release();
        stream_ = nullptr;
        return false;
    }

    writer_ = sw;
    ok_ = true;
    LogF("mp4: open %dx%d @%dfps %dkbps", w_, h_, fps_, bitrate / 1000);
    return true;
}

bool VideoWriter::Write(const BYTE* bgra, int stride, long long timeNs, long long durNs)
{
    if (!ok_ || !writer_) return false;
    IMFSinkWriter* sw = (IMFSinkWriter*)writer_;

    const int need = w_ * 4 * h_;
    IMFMediaBuffer* mb = nullptr;
    if (FAILED(MFCreateMemoryBuffer((DWORD)need, &mb))) return false;

    BYTE* dst = nullptr;
    DWORD cap = 0;
    if (FAILED(mb->Lock(&dst, &cap, nullptr))) { mb->Release(); return false; }
    // RGB32 在 MF 里是自下而上的（第一行是画面最底部），而抓屏 DIB 是自上而下的。
    // 这里把行序倒过来写，否则成片会上下颠倒。
    for (int y = 0; y < h_; ++y) {
        std::memcpy(dst + (size_t)(h_ - 1 - y) * w_ * 4, bgra + (size_t)y * stride,
                    (size_t)w_ * 4);
    }
    mb->Unlock();
    mb->SetCurrentLength((DWORD)need);

    IMFSample* sample = nullptr;
    if (FAILED(MFCreateSample(&sample))) { mb->Release(); return false; }
    sample->AddBuffer(mb);
    mb->Release();
    sample->SetSampleTime(timeNs / 100);
    sample->SetSampleDuration(durNs / 100);

    HRESULT hr = sw->WriteSample((DWORD)(INT_PTR)stream_, sample);
    sample->Release();
    if (FAILED(hr)) {
        LogF("mp4: WriteSample FAILED 0x%08X", (unsigned)hr);
        ok_ = false;
        return false;
    }
    return true;
}

bool VideoWriter::Close()
{
    if (writer_) {
        IMFSinkWriter* sw = (IMFSinkWriter*)writer_;
        if (ok_) sw->Finalize();
        sw->Release();
        writer_ = nullptr;
    }
    stream_ = nullptr;
    ok_ = false;
    return true;
}

// ---------------- 读 MP4 → GIF ----------------

void ScaleBgra(const BYTE* src, int sw, int sh, BYTE* dst, int dw, int dh)
{
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return;

    if (dw <= sw && dh <= sh) {
        // 盒式平均：缩小后文字边缘比最近邻干净，也没有 HALFTONE 的振铃
        for (int y = 0; y < dh; ++y) {
            int sy0 = y * sh / dh, sy1 = (y + 1) * sh / dh;
            if (sy1 <= sy0) sy1 = sy0 + 1;
            for (int x = 0; x < dw; ++x) {
                int sx0 = x * sw / dw, sx1 = (x + 1) * sw / dw;
                if (sx1 <= sx0) sx1 = sx0 + 1;
                int r = 0, g = 0, b = 0, n = 0;
                for (int sy = sy0; sy < sy1; ++sy) {
                    const BYTE* row = src + ((size_t)sy * sw + sx0) * 4;
                    for (int sx = sx0; sx < sx1; ++sx, row += 4) {
                        b += row[0]; g += row[1]; r += row[2]; ++n;
                    }
                }
                BYTE* d = dst + ((size_t)y * dw + x) * 4;
                d[0] = (BYTE)(b / n);
                d[1] = (BYTE)(g / n);
                d[2] = (BYTE)(r / n);
                d[3] = 255;
            }
        }
    } else {
        for (int y = 0; y < dh; ++y) {
            const BYTE* row = src + (size_t)(y * sh / dh) * sw * 4;
            BYTE* d = dst + (size_t)y * dw * 4;
            for (int x = 0; x < dw; ++x, d += 4) {
                const BYTE* s = row + (size_t)(x * sw / dw) * 4;
                d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255;
            }
        }
    }
}

