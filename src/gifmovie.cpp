// GIF 播放：WIC 解码 + 逐帧合成，只保留当前一帧，贴图/预览共用
#include "rec_internal.h"
#include <algorithm>
#include <cstring>
#include <propvarutil.h>

bool GifMovie::Open(const wchar_t* path)
{
    Close();

    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&fac_)))) return false;
    if (FAILED(fac_->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                                               WICDecodeMetadataCacheOnDemand, &dec_))) {
        Close();
        return false;
    }
    if (FAILED(dec_->GetFrameCount(&frames_)) || frames_ == 0) { Close(); return false; }

    IWICBitmapFrameDecode* f0 = nullptr;
    if (FAILED(dec_->GetFrame(0, &f0)) || !f0) { Close(); return false; }
    UINT w = 0, h = 0;
    f0->GetSize(&w, &h);
    f0->Release();
    if (!w || !h || w > 8192 || h > 8192) { Close(); return false; }

    w_ = (int)w;
    h_ = (int)h;
    canvas_.assign((size_t)w_ * h_ * 4, 0);
    frame_.assign((size_t)w_ * h_ * 4, 0);
    cur_ = 0;
    started_ = false;
    return true;
}

void GifMovie::Close()
{
    if (conv_) { conv_->Release(); conv_ = nullptr; }
    if (dec_) { dec_->Release(); dec_ = nullptr; }
    if (fac_) { fac_->Release(); fac_ = nullptr; }
    frames_ = 0;
    cur_ = 0;
    started_ = false;
    canvas_.clear();
    frame_.clear();
}

bool GifMovie::Next()
{
    if (!dec_ || frames_ == 0) return false;

    UINT index = started_ ? (cur_ + 1) % frames_ : 0;
    if (!started_) canvas_.assign(canvas_.size(), 0);  // 从第一帧重新合成

    IWICBitmapFrameDecode* f = nullptr;
    if (FAILED(dec_->GetFrame(index, &f)) || !f) { cur_ = index; return false; }  // 不卡死在同一帧

    // 格式转换器是一次性的：Initialize 过后换成别的帧会返回 WRONGSTATE，
    // 之前"忽略返回值"就导致永远在画第 0 帧（贴图看起来不动）。每帧重建一个。
    if (conv_) {
        conv_->Release();
        conv_ = nullptr;
    }
    if (FAILED(fac_->CreateFormatConverter(&conv_))) { f->Release(); return false; }
    if (FAILED(conv_->Initialize(f, GUID_WICPixelFormat32bppBGRA,
                                 WICBitmapDitherTypeNone, nullptr, 0.0,
                                 WICBitmapPaletteTypeCustom))) {
        conv_->Release();
        conv_ = nullptr;
        f->Release();
        return false;
    }
    f->Release();

    UINT stride = (UINT)w_ * 4;
    if (FAILED(conv_->CopyPixels(nullptr, stride, (UINT)frame_.size(), frame_.data()))) return false;

    // 只把不透明的像素盖到画布上：我们自己的编码器写的就是"整幅 + 透明差分"
    for (size_t i = 0, n = (size_t)w_ * h_; i < n; ++i) {
        BYTE a = frame_[i * 4 + 3];
        if (a == 0) continue;
        canvas_[i * 4 + 0] = frame_[i * 4 + 0];
        canvas_[i * 4 + 1] = frame_[i * 4 + 1];
        canvas_[i * 4 + 2] = frame_[i * 4 + 2];
        canvas_[i * 4 + 3] = 255;
    }

    // 延时：读 GIF 的帧元数据（单位 1/100 秒）
    IWICMetadataQueryReader* q = nullptr;
    delayMs_ = 80;

    IWICBitmapFrameDecode* f2 = nullptr;
    if (SUCCEEDED(dec_->GetFrame(index, &f2)) && f2) {
        if (SUCCEEDED(f2->GetMetadataQueryReader(&q)) && q) {
            PROPVARIANT v;
            PropVariantInit(&v);
            if (SUCCEEDED(q->GetMetadataByName(L"/grctlext/Delay", &v))) {
                int cs = 0;
                if (v.vt == VT_UI2) cs = v.uiVal;
                else if (v.vt == VT_UI4) cs = (int)v.ulVal;
                if (cs > 0) delayMs_ = cs * 10;
            }
            PropVariantClear(&v);
            q->Release();
        }
        f2->Release();
    }
    if (delayMs_ < 20) delayMs_ = 20;

    cur_ = index;
    started_ = true;
    return true;
}
