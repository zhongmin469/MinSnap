// MP4 → GIF：SourceReader 只负责解封装（拿压缩帧），H.264 交给解码 MFT 直接解，
// 出来是 NV12，自己转 BGRA，再走 gifenc 出图。
//
// 为什么不用 SourceReader 自带的“设输出类型为 NV12”那条路：
// 那条路会让 MF 在内部插入解码 + 视频转换器，在这台机器上会直接卡死在
// 第一次 ReadSample 里（软解/DXVA/视频转换器都试过）。源码级拆开以后稳定。
#include "rec_internal.h"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include <algorithm>
#include <cstring>
#include <vector>

// NV12（BT.709 有限范围）→ BGRA。
static void Nv12ToBgra(const BYTE* y, int yStride, const BYTE* uv, int uvStride,
                       int w, int h, BYTE* dst, int dstStride, bool bottomUp)
{
    for (int r = 0; r < h; ++r) {
        const BYTE* yrow = bottomUp ? (y + (size_t)yStride * (h - 1 - r))
                                    : (y + (size_t)yStride * r);
        const BYTE* uvrow = bottomUp ? (uv + (size_t)uvStride * (h / 2 - 1 - r / 2))
                                     : (uv + (size_t)uvStride * (r / 2));
        BYTE* out = dst + (size_t)dstStride * r;
        for (int c = 0; c < w; ++c) {
            int Y = (int)yrow[c] - 16;
            if (Y < 0) Y = 0;
            int U = (int)uvrow[(c / 2) * 2 + 0] - 128;
            int V = (int)uvrow[(c / 2) * 2 + 1] - 128;
            int R = (298 * Y + 409 * V + 128) >> 8;
            int G = (298 * Y - 100 * U - 208 * V + 128) >> 8;
            int B = (298 * Y + 516 * U + 128) >> 8;
            if (R < 0) R = 0; else if (R > 255) R = 255;
            if (G < 0) G = 0; else if (G > 255) G = 255;
            if (B < 0) B = 0; else if (B > 255) B = 255;
            out[0] = (BYTE)B;
            out[1] = (BYTE)G;
            out[2] = (BYTE)R;
            out[3] = 255;
            out += 4;
        }
    }
}

bool Mp4ToGif(const wchar_t* mp4, const wchar_t* gif, int outW, int fps, int loop,
              volatile long* cancelFlag)
{
    if (fps <= 0) fps = 15;
    if (!MfStartupOnce()) return false;
    LogF("gif: start %ls", mp4);

    bool ok = false;
    IMFSourceReader* reader = nullptr;
    IMFTransform* dec = nullptr;
    IMFMediaType* native = nullptr;
    GifEncoder enc;
    std::vector<IMFSample*> packets;
    std::vector<BYTE> src, scaled;
    int sw = 0, sh = 0, dw = 0, dh = 0;

    do {
        IMFAttributes* rattrs = nullptr;
        MFCreateAttributes(&rattrs, 1);
        if (rattrs) rattrs->SetUINT32(MF_SOURCE_READER_DISABLE_DXVA, TRUE);
        HRESULT hr = MFCreateSourceReaderFromURL(mp4, rattrs, &reader);
        if (rattrs) rattrs->Release();
        if (FAILED(hr)) { LogF("gif: source reader FAILED 0x%08X", (unsigned)hr); break; }

        hr = reader->GetNativeMediaType(0, 0, &native);
        if (FAILED(hr) || !native) { LogF("gif: native type FAILED"); break; }
        UINT32 w = 0, h = 0;
        MFGetAttributeSize(native, MF_MT_FRAME_SIZE, &w, &h);
        if (!w || !h) { LogF("gif: no frame size"); break; }
        sw = (int)w;
        sh = (int)h;

        // 1) 先只解封装，把压缩帧全部读进内存（几分钟的录屏也就几十 MB）
        for (;;) {
            if (cancelFlag && *cancelFlag) break;
            if (packets.size() > 100000) break;
            DWORD flags = 0;
            LONGLONG ts = 0;
            IMFSample* s = nullptr;
            hr = reader->ReadSample(0, 0, nullptr, &flags, &ts, &s);
            if (FAILED(hr)) { LogF("gif: ReadSample FAILED 0x%08X", (unsigned)hr); break; }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (s) s->Release();
                break;
            }
            if (s) packets.push_back(s);
        }
        if (cancelFlag && *cancelFlag) break;
        if (packets.empty()) { LogF("gif: no packets"); break; }
        LogF("gif: packets=%d", (int)packets.size());

        // 2) 建解码 MFT
        hr = CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dec));
        if (FAILED(hr)) { LogF("gif: decoder create FAILED 0x%08X", (unsigned)hr); break; }
        IMFAttributes* dattr = nullptr;
        if (SUCCEEDED(dec->GetAttributes(&dattr)) && dattr) {
            UINT32 isAsync = 0;
            if (SUCCEEDED(dattr->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync)) && isAsync)
                dattr->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, TRUE);
            dattr->Release();
        }
        hr = dec->SetInputType(0, native, 0);
        if (FAILED(hr)) { LogF("gif: dec set input FAILED 0x%08X", (unsigned)hr); break; }

        IMFMediaType* odesc = nullptr;
        MFCreateMediaType(&odesc);
        odesc->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        odesc->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        MFSetAttributeSize(odesc, MF_MT_FRAME_SIZE, w, h);
        odesc->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeRatio(odesc, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        hr = dec->SetOutputType(0, odesc, 0);
        odesc->Release();
        if (FAILED(hr)) { LogF("gif: dec set output FAILED 0x%08X", (unsigned)hr); break; }

        // sw/sh 是我们想要的成片尺寸（来自源类型）；解码器实际给的可能是补齐后的
        // 尺寸（600×400 常见给成 800×600），srcW/srcH 单独记，别混用。
        sw = (int)w;
        sh = (int)h;
        int srcW = sw, srcH = sh;
        int typeStride = 0;  // 解码器输出类型里声明的行宽（最可靠）

        dw = outW > 0 ? outW : sw;
        dw &= ~1;
        if (dw < 16) dw = sw & ~1;
        if (dw > (sw & ~1)) dw = sw & ~1;
        dh = (int)((long long)sh * dw / (sw ? sw : 1)) & ~1;
        if (dh < 16) dh = sh & ~1;

        src.assign((size_t)srcW * srcH * 4, 0);
        scaled.assign((size_t)dw * dh * 4, 0);
        if (!enc.Open(gif, dw, dh, loop)) { LogF("gif: encoder open FAILED"); break; }

        MFT_OUTPUT_STREAM_INFO si{};
        dec->GetOutputStreamInfo(0, &si);
        const bool mftAlloc = (si.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
        LogF("gif: decode %dx%d -> %dx%d fps=%d osize=%u", sw, sh, dw, dh, fps,
             (unsigned)si.cbSize);

        const int delayCs = std::max(2, (100 + fps / 2) / fps);
        LONGLONG nextIndex = 0;
        int decoded = 0, written = 0;
        bool draining = false;
        int stall = 0;
        int scCount = 0;

        for (size_t i = 0; i <= packets.size() && !ok; ++i) {
            if (cancelFlag && *cancelFlag) break;
            if (i < packets.size()) {
                HRESULT ph = dec->ProcessInput(0, packets[i], 0);
                if (ph == MF_E_NOTACCEPTING) {
                    // 输出队列满了，先抽干再喂
                    --i;
                    if (++stall > 512) { LogF("gif: input stalled"); break; }
                } else if (FAILED(ph)) {
                    LogF("gif: ProcessInput[%d] FAILED 0x%08X", (int)i, (unsigned)ph);
                } else {
                    stall = 0;
                }
            } else if (!draining) {
                dec->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                draining = true;
            }

            for (;;) {
                MFT_OUTPUT_DATA_BUFFER odb{};
                IMFSample* outs = nullptr;
                if (mftAlloc) {
                    // MFT 自带样本
                } else {
                    MFCreateSample(&outs);
                    IMFMediaBuffer* mb = nullptr;
                    DWORD need = si.cbSize ? si.cbSize : (DWORD)((size_t)sw * sh * 3 / 2);
                    if (FAILED(MFCreateMemoryBuffer(need, &mb))) { if (outs) outs->Release(); odb.pSample = nullptr; }
                    if (mb) { outs->AddBuffer(mb); mb->Release(); }
                }
                odb.pSample = outs;
                DWORD status = 0;
                HRESULT oh = dec->ProcessOutput(0, 1, &odb, &status);
                if (oh == MF_E_TRANSFORM_NEED_MORE_INPUT) { if (outs) outs->Release(); break; }
                if (oh == MF_E_TRANSFORM_STREAM_CHANGE) {
                    if (++scCount > 8) {
                        LogF("gif: too many stream changes");
                        if (outs) outs->Release();
                        break;
                    }
                    LogF("gif: stream change #%d", scCount);
                    // 解码器要换输出类型：拿它推荐的（通常是补齐到 16 的尺寸）重设一次
                    IMFMediaType* nt = nullptr;
                    if (SUCCEEDED(dec->GetOutputAvailableType(0, 0, &nt)) && nt) {
                        UINT32 ow = 0, oh = 0;
                        if (SUCCEEDED(dec->SetOutputType(0, nt, 0))) {
                            MFGetAttributeSize(nt, MF_MT_FRAME_SIZE, &ow, &oh);
                            if (ow && oh) { srcW = (int)ow; srcH = (int)oh; }
                            UINT32 st = 0;
                            if (SUCCEEDED(nt->GetUINT32(MF_MT_DEFAULT_STRIDE, &st)) &&
                                (LONG)(INT32)st > 0)
                                typeStride = (int)(LONG)(INT32)st;
                        }
                        nt->Release();
                    }
                    dec->GetOutputStreamInfo(0, &si);
                    src.assign((size_t)srcW * srcH * 4, 0);
                    LogF("gif: source now %dx%d", srcW, srcH);
                    if (outs) outs->Release();
                    continue;
                }
                if (FAILED(oh) || !odb.pSample) { if (outs) outs->Release(); break; }

                ++decoded;
                LONGLONG ts = 0;
                odb.pSample->GetSampleTime(&ts);
                LONGLONG wantIdx = ts * fps / 10000000LL;
                if (wantIdx >= nextIndex) {
                    IMFMediaBuffer* mb = nullptr;
                    if (SUCCEEDED(odb.pSample->ConvertToContiguousBuffer(&mb)) && mb) {
                        // 优先走 2D 接口：它直接给出行间距(pitch)，不用猜。
                        // 解码器输出常把 600 宽补成 800 行宽，猜错就整幅歪斜。
                        IMF2DBuffer* b2 = nullptr;
                        BYTE* p = nullptr;
                        LONG pitch = 0;
                        if (SUCCEEDED(mb->QueryInterface(IID_PPV_ARGS(&b2))) && b2 &&
                            SUCCEEDED(b2->Lock2D(&p, &pitch)) && p && pitch > 0) {
                            int stride = pitch;
                            int cw = sw < stride ? sw : stride;
                            int ch = srcH < sh ? srcH : sh;
                            Nv12ToBgra(p, stride, p + (size_t)stride * srcH, stride,
                                       cw, ch, src.data(), sw * 4, false);
                            ScaleBgra(src.data(), sw, sh, scaled.data(), dw, dh);
                            if (enc.AddFrame(scaled.data(), dw * 4, delayCs)) {
                                ++written;
                                if ((written % 50) == 0)
                                    LogF("gif: written=%d t=%dms", written, (int)GetTickCount64());
                            }
                            b2->Unlock2D();
                            b2->Release();
                            mb->Release();
                            nextIndex = wantIdx + 1;
                            odb.pSample->Release();
                            outs = nullptr;
                            continue;
                        }
                        if (b2) b2->Release();

                        BYTE* lp = nullptr;
                        DWORD len = 0;
                        if (SUCCEEDED(mb->Lock(&lp, &len, nullptr)) && lp) {
                            // NV12 的行宽经常被解码器对齐（600 宽 → 800 行宽），
                            // 直接用宽当 stride 会让画面逐行错位（斜条纹）；
                            // 同理色度平面的起点要按补齐后的高度算。
                            int stride = 0;
                            bool bottomUp = false;
                            UINT32 ms = 0;
                            if (SUCCEEDED(odb.pSample->GetUINT32(MF_MT_DEFAULT_STRIDE, &ms))) {
                                LONG s = (LONG)(INT32)ms;
                                if (s < 0) { bottomUp = true; s = -s; }
                                if (s > 0) stride = (int)s;
                            }
                            if (!stride && typeStride > 0) stride = typeStride;
                            // 最后兜底：用 MFT 声明的输出缓冲大小反推 cbSize = stride*h*3/2
                            if (!stride && si.cbSize)
                                stride = (int)(si.cbSize / ((size_t)srcH * 3 / 2));
                            if (stride < srcW) stride = srcW;
                            size_t need = (size_t)stride * srcH + (size_t)stride * (srcH / 2);
                            if (len >= need) {
                                int cw = sw < stride ? sw : stride;
                                int ch = srcH < sh ? srcH : sh;
                                Nv12ToBgra(lp, stride, lp + (size_t)stride * srcH, stride,
                                           cw, ch, src.data(), sw * 4, bottomUp);
                                ScaleBgra(src.data(), sw, sh, scaled.data(), dw, dh);
                                if (enc.AddFrame(scaled.data(), dw * 4, delayCs)) {
                                    ++written;
                                    if ((written % 50) == 0)
                                        LogF("gif: written=%d t=%dms", written,
                                             (int)GetTickCount64());
                                }
                            }
                            mb->Unlock();
                        }
                        mb->Release();
                    }
                    nextIndex = wantIdx + 1;
                }
                odb.pSample->Release();
                outs = nullptr;
            }

            if (draining && i >= packets.size()) break;
        }

        LogF("gif: decoded=%d written=%d", decoded, written);
        ok = written > 0;
    } while (false);

    enc.Close();
    for (auto* p : packets) p->Release();
    if (native) native->Release();
    if (dec) dec->Release();
    if (reader) reader->Release();
    LogF("gif: done ok=%d", (int)ok);
    return ok;
}


