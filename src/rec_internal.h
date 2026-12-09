// 录制内部接口：GIF 编解码、MP4 写入、抓帧会话之间用。
// 只有 rec*.cpp / pin.cpp 会包含。
#pragma once

#include "app.h"
#include <objidl.h>
#include <wincodec.h>
#include <vector>

// ---------------- GIF 编码（gifenc.cpp） ----------------
class GifEncoder {
public:
    ~GifEncoder() { Close(); }
    bool Open(const wchar_t* path, int w, int h, int loopCount);  // loopCount 0 = 无限
    // BGRA，top-down，stride 为字节跨度；delayCs 单位 1/100 秒
    bool AddFrame(const BYTE* bgra, int stride, int delayCs);
    bool Close();
    int  LastFrameBytes() const { return lastBytes_; }
    long long Bytes() const { return written_; }

private:
    void* file_ = nullptr;  // HANDLE
    int w_ = 0, h_ = 0;
    bool ok_ = false;
    long long written_ = 0;
    int lastBytes_ = 0;
    std::vector<BYTE> buf_;
    std::vector<BYTE> prev_;  // 上一帧的索引图
    int pendingDelay_ = 0;
    bool Flush();

    bool WriteAll(const void* p, int n);
};

// ---------------- GIF 播放（gifmovie.cpp） ----------------
// 只保留当前合成帧：贴图和预览都靠它，长图也不吃内存
class GifMovie {
public:
    ~GifMovie() { Close(); }
    bool Open(const wchar_t* path);
    void Close();
    bool Next();  // 前进一帧并合成，循环
    const BYTE* Pixels() const { return canvas_.empty() ? nullptr : canvas_.data(); }
    int  Width() const { return w_; }
    int  Height() const { return h_; }
    int  DelayMs() const { return delayMs_; }
    int  FrameCount() const { return (int)frames_; }
    int  CurIndex() const { return (int)cur_; }        // 贴图进度条用

private:
    IWICImagingFactory* fac_ = nullptr;
    IWICBitmapDecoder* dec_ = nullptr;
    IWICFormatConverter* conv_ = nullptr;
    UINT frames_ = 0, cur_ = 0;
    int w_ = 0, h_ = 0, delayMs_ = 80;
    bool started_ = false;
    std::vector<BYTE> canvas_;  // BGRA 合成结果
    std::vector<BYTE> frame_;   // 单帧解码缓冲
};

// ---------------- MP4 写入（vid.cpp，Media Foundation） ----------------
class VideoWriter {
public:
    ~VideoWriter() { Close(); }
    bool Open(const wchar_t* path, int w, int h, int fps, int bitrate);
    // bgra: top-down，stride = w*4；timeNs 从 0 开始
    bool Write(const BYTE* bgra, int stride, long long timeNs, long long durNs);
    bool Close();

private:
    void* writer_ = nullptr;   // IMFSinkWriter*
    void* stream_ = nullptr;   // IMFMediaType*（输入）
    int w_ = 0, h_ = 0, fps_ = 30;
    bool ok_ = false;
};

bool MfStartupOnce();
void MfShutdown();
bool MfHasH264Encoder();
// 从 MP4 按目标帧率抽帧、缩放，编码成 GIF。阻塞调用，返回是否成功。
bool Mp4ToGif(const wchar_t* mp4, const wchar_t* gif, int outW, int fps, int loop,
              volatile long* cancelFlag);

// 缩放到指定宽度的 BGRA（HALFTONE），高度按比例
void ScaleBgra(const BYTE* src, int sw, int sh, BYTE* dst, int dw, int dh);
