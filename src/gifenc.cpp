// GIF89a 编码：中位切分调色板 + LZW + 帧间透明差分
// 不依赖第三方库，代码体积约 20KB，换来的是体积和调色板完全可控。
#include "rec_internal.h"
#include <algorithm>
#include <cstring>

namespace {

const int kMaxColors = 255;  // 255 号索引留给"与上一帧相同"的透明像素

struct Cin {
    BYTE r, g, b;
    int n;
};

struct Box {
    int begin = 0, end = 0;  // [begin, end) 在 bins 里的范围
    long long n = 0;
    int rmin = 31, rmax = 0, gmin = 31, gmax = 0, bmin = 31, bmax = 0;
};

int ChannelRange(const Box& b, int ch)
{
    if (ch == 0) return b.rmax - b.rmin;
    if (ch == 1) return b.gmax - b.gmin;
    return b.bmax - b.bmin;
}

BYTE ChannelVal(const Cin& c, int ch)
{
    return ch == 0 ? c.r : (ch == 1 ? c.g : c.b);
}

void Recompute(Box& b, const std::vector<Cin>& bins)
{
    b.n = 0;
    b.rmin = b.gmin = b.bmin = 31;
    b.rmax = b.gmax = b.bmax = 0;
    for (int i = b.begin; i < b.end; ++i) {
        const Cin& c = bins[i];
        b.n += c.n;
        if (c.r < b.rmin) b.rmin = c.r;
        if (c.r > b.rmax) b.rmax = c.r;
        if (c.g < b.gmin) b.gmin = c.g;
        if (c.g > b.gmax) b.gmax = c.g;
        if (c.b < b.bmin) b.bmin = c.b;
        if (c.b > b.bmax) b.bmax = c.b;
    }
}

// 返回调色板个数；pal[i] = RGB
int BuildPalette(const BYTE* bgra, int w, int h, int stride, BYTE pal[][3])
{
    static std::vector<int> hist;  // 32768 个 5:5:5 桶，跨帧复用避免反复分配
    if (hist.empty()) hist.assign(32768, 0);
    std::memset(hist.data(), 0, hist.size() * sizeof(int));

    for (int y = 0; y < h; ++y) {
        const BYTE* row = bgra + (size_t)y * stride;
        for (int x = 0; x < w; ++x, row += 4) {
            int key = ((row[2] >> 3) << 10) | ((row[1] >> 3) << 5) | (row[0] >> 3);
            hist[key]++;
        }
    }

    std::vector<Cin> bins;
    bins.reserve(4096);
    for (int k = 0; k < 32768; ++k) {
        if (!hist[k]) continue;
        Cin c;
        c.r = (BYTE)(k >> 10);
        c.g = (BYTE)((k >> 5) & 31);
        c.b = (BYTE)(k & 31);
        c.n = hist[k];
        bins.push_back(c);
    }
    if (bins.empty()) {
        pal[0][0] = pal[0][1] = pal[0][2] = 0;
        return 1;
    }

    std::vector<Box> boxes;
    Box all;
    all.begin = 0;
    all.end = (int)bins.size();
    Recompute(all, bins);
    boxes.push_back(all);

    while ((int)boxes.size() < kMaxColors) {
        // 挑元素最多、且还有可切空间的盒子
        int pick = -1;
        long long best = 0;
        for (int i = 0; i < (int)boxes.size(); ++i) {
            const Box& b = boxes[i];
            if (b.end - b.begin < 2) continue;
            if (ChannelRange(b, 0) + ChannelRange(b, 1) + ChannelRange(b, 2) == 0) continue;
            if (b.n > best) { best = b.n; pick = i; }
        }
        if (pick < 0) break;

        Box& b = boxes[pick];
        int ch = 0, cr = ChannelRange(b, 0);
        for (int k = 1; k < 3; ++k) {
            int r = ChannelRange(b, k);
            if (r > cr) { cr = r; ch = k; }
        }
        if (cr == 0) break;

        std::sort(bins.begin() + b.begin, bins.begin() + b.end,
                  [ch](const Cin& a, const Cin& c) { return ChannelVal(a, ch) < ChannelVal(c, ch); });

        long long half = b.n / 2, acc = 0;
        int cut = b.begin + 1;
        for (int i = b.begin; i < b.end - 1; ++i) {
            acc += bins[i].n;
            if (acc >= half) { cut = i + 1; break; }
        }
        if (cut <= b.begin) cut = b.begin + 1;
        if (cut >= b.end) cut = b.end - 1;

        Box left, right;
        left.begin = b.begin;  left.end = cut;
        right.begin = cut;     right.end = b.end;
        Recompute(left, bins);
        Recompute(right, bins);
        boxes[pick] = left;
        boxes.push_back(right);
    }

    int n = (int)boxes.size();
    for (int i = 0; i < n; ++i) {
        long long sr = 0, sg = 0, sb = 0, sn = 0;
        for (int k = boxes[i].begin; k < boxes[i].end; ++k) {
            const Cin& c = bins[k];
            sr += (long long)c.r * c.n;
            sg += (long long)c.g * c.n;
            sb += (long long)c.b * c.n;
            sn += c.n;
        }
        if (sn == 0) sn = 1;
        // 5bit → 8bit 用 (v*255+15)/31，别直接 <<3，否则整体偏暗
        // 调色板统一存 RGB（0=R,1=G,2=B），跟最近色查找、LCT 写入的顺序保持一致；
        // 这里以前存成 BGR 而查找按 RGB 比，颜色会整体错位（黑屏/串色）。
        pal[i][0] = (BYTE)((sr / sn) * 255 / 31);
        pal[i][1] = (BYTE)((sg / sn) * 255 / 31);
        pal[i][2] = (BYTE)((sb / sn) * 255 / 31);
    }
    return n;
}

struct BitWriter {
    std::vector<BYTE>& out;
    int codeSize = 9;
    unsigned cur = 0;
    int bits = 0;
    explicit BitWriter(std::vector<BYTE>& o) : out(o) {}
    void Put(int code)
    {
        cur |= (unsigned)code << bits;
        bits += codeSize;
        while (bits >= 8) {
            out.push_back((BYTE)(cur & 0xFF));
            cur >>= 8;
            bits -= 8;
        }
    }
    void Flush()
    {
        if (bits > 0) {
            out.push_back((BYTE)(cur & 0xFF));
            cur = 0;
            bits = 0;
        }
    }
};

void LzwEncode(const BYTE* idx, int n, std::vector<BYTE>& out)
{
    const int kHash = 5003;
    std::vector<int> htab(kHash), codetab(kHash);
    std::fill(htab.begin(), htab.end(), -1);

    BitWriter bw(out);
    bw.Put(256);  // clear

    int next = 258;
    int ent = idx[0];
    for (int i = 1; i < n; ++i) {
        int c = idx[i];
        int key = (ent << 8) | c;
        // 起始槽位先归一化到 [0, kHash)，否则 h==0 时 disp=kHash-h 会变成整圈探步，
        // 直接死循环（全黑帧里 ent=0、c=0 就必然踩到，表现为"编码卡死、CPU 满"）。
        int h = (((c << 4) ^ ent) & 0x7FFFFFFF) % kHash;
        int disp = kHash - h;
        if (disp <= 0 || disp >= kHash) disp = 1;
        bool found = false;
        while (htab[h] >= 0) {
            if (htab[h] == key) { ent = codetab[h]; found = true; break; }
            h -= disp;
            if (h < 0) h += kHash;
        }
        if (found) continue;

        bw.Put(ent);
        if (next < 4096) {
            htab[h] = key;
            codetab[h] = next++;
            // 码长切换必须比"能表示的最大码"晚一步收紧：解码器在收到第 511 个码后
            // 就切到 10 位，编码器这里若写成 next > (1<<codeSize) 会多发一个 9 位码，
            // 之后整条流全部错位（画面表现为斜条纹）。
            if (next > (1 << bw.codeSize) && bw.codeSize < 12) bw.codeSize++;
        } else {
            bw.Put(256);
            std::fill(htab.begin(), htab.end(), -1);
            next = 258;
            bw.codeSize = 9;
        }
        ent = c;
    }
    bw.Put(ent);
    bw.Put(257);  // end
    bw.Flush();
}

}  // namespace

bool GifEncoder::WriteAll(const void* p, int n)
{
    if (!file_ || n <= 0) return true;
    DWORD wrote = 0;
    if (!WriteFile((HANDLE)file_, p, (DWORD)n, &wrote, nullptr)) return false;
    written_ += wrote;
    return (int)wrote == n;
}

bool GifEncoder::Open(const wchar_t* path, int w, int h, int loopCount)
{
    Close();
    w_ = w;
    h_ = h;
    // 首帧不能参与差分：prev_ 若预填 0，等于拿"全 0 索引"当上一帧，
    // 结果所有落在调色板 0 号的像素都被当成"没变"而透明掉（整屏发黑）。
    prev_.clear();
    pendingDelay_ = 0;
    written_ = 0;

    file_ = CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file_ == INVALID_HANDLE_VALUE) { file_ = nullptr; return false; }

    BYTE head[13] = { 'G', 'I', 'F', '8', '9', 'a', 0, 0, 0, 0, 0, 0, 0 };
    head[6] = (BYTE)(w & 0xFF);
    head[7] = (BYTE)(w >> 8);
    head[8] = (BYTE)(h & 0xFF);
    head[9] = (BYTE)(h >> 8);
    head[10] = 0xF7;  // 有全局色表、8 位色深、256 项
    head[11] = 0;
    head[12] = 0;

    bool ok = WriteAll(head, 13);
    // 全局色表占位（每帧自带局部色表）
    if (ok) {
        BYTE gct[256 * 3] = {};
        ok = WriteAll(gct, sizeof(gct));
    }
    if (ok) {
        BYTE app[19] = { 0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E',
                         '2', '.', '0', 0x03, 0x01, 0, 0, 0 };
        app[16] = (BYTE)(loopCount & 0xFF);
        app[17] = (BYTE)(loopCount >> 8);
        ok = WriteAll(app, 19);
    }
    ok_ = ok;
    if (!ok) Close();
    return ok;
}

bool GifEncoder::AddFrame(const BYTE* bgra, int stride, int delayCs)
{
    if (!ok_) return false;
    if (delayCs < 2) delayCs = 2;

    BYTE pal[256][3] = {};
    int npal = BuildPalette(bgra, w_, h_, stride, pal);

    // 每个 5:5:5 桶按需算最近色，免得整帧 8M 次比较
    static std::vector<BYTE> lut;
    static std::vector<BYTE> lutValid;
    if (lut.size() != 32768) { lut.assign(32768, 0); lutValid.assign(32768, 0); }
    std::memset(lutValid.data(), 0, 32768);

    const int npx = w_ * h_;
    std::vector<BYTE> idx((size_t)npx);
    int changed = 0;
    const bool diff = !prev_.empty();

    for (int y = 0; y < h_; ++y) {
        const BYTE* row = bgra + (size_t)y * stride;
        BYTE* dst = idx.data() + (size_t)y * w_;
        for (int x = 0; x < w_; ++x, row += 4) {
            int key = ((row[2] >> 3) << 10) | ((row[1] >> 3) << 5) | (row[0] >> 3);
            BYTE v = lutValid[key];
            if (!v) {
                int best = 0;
                int bd = 1 << 30;
                int r5 = ((key >> 10) & 31) * 255 / 31;
                int g5 = ((key >> 5) & 31) * 255 / 31;
                int b5 = (key & 31) * 255 / 31;
                for (int i = 0; i < npal; ++i) {
                    int dr = r5 - pal[i][0], dg = g5 - pal[i][1], db = b5 - pal[i][2];
                    int d = dr * dr + dg * dg + db * db;
                    if (d < bd) { bd = d; best = i; }
                }
                v = (BYTE)(best + 1);  // 0 表示"没算过"，所以 +1
                lut[key] = v;
                lutValid[key] = v;
            }
            BYTE c = (BYTE)(v - 1);
            size_t p = (size_t)y * w_ + x;
            if (diff && c == prev_[p]) {
                dst[x] = 255;  // 透明 = 与上一帧相同
            } else {
                dst[x] = c;
                ++changed;
            }
        }
    }

    if (diff && changed == 0) {
        // 整帧没变：把时长累加到下一帧，不写数据
        pendingDelay_ += delayCs;
        if (pendingDelay_ < 3000) return true;
        // 停太久就写一帧"只有一个像素"的占位，保住时间轴
        pendingDelay_ = 0;
    }

    delayCs += pendingDelay_;
    pendingDelay_ = 0;
    if (delayCs > 65535) delayCs = 65535;

    buf_.clear();
    // 图形控制扩展：disposal=1(不处置) + 透明色 255
    BYTE gce[8] = { 0x21, 0xF9, 0x04, 0x05, 0, 0, 0xFF, 0x00 };
    gce[4] = (BYTE)(delayCs & 0xFF);
    gce[5] = (BYTE)(delayCs >> 8);
    buf_.insert(buf_.end(), gce, gce + 8);

    // 图像描述符：整幅、带局部色表
    BYTE id[10] = { 0x2C, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    id[5] = (BYTE)(w_ & 0xFF);
    id[6] = (BYTE)(w_ >> 8);
    id[7] = (BYTE)(h_ & 0xFF);
    id[8] = (BYTE)(h_ >> 8);
    id[9] = 0x87;  // 局部色表、256 项
    buf_.insert(buf_.end(), id, id + 10);

    BYTE lct[256 * 3] = {};
    for (int i = 0; i < npal; ++i) {
        lct[i * 3 + 0] = pal[i][0];
        lct[i * 3 + 1] = pal[i][1];
        lct[i * 3 + 2] = pal[i][2];
    }
    buf_.insert(buf_.end(), lct, lct + sizeof(lct));

    buf_.push_back(0x08);  // LZW 最小码长
    std::vector<BYTE> packed;
    packed.reserve(npx / 2 + 64);
    LzwEncode(idx.data(), npx, packed);

    for (size_t off = 0; off < packed.size(); off += 255) {
        int n = (int)std::min<size_t>(255, packed.size() - off);
        buf_.push_back((BYTE)n);
        buf_.insert(buf_.end(), packed.begin() + off, packed.begin() + off + n);
    }
    buf_.push_back(0x00);

    lastBytes_ = (int)buf_.size();

    if (!WriteAll(buf_.data(), (int)buf_.size())) { ok_ = false; return false; }

    if (changed > 0) prev_ = idx;
    return true;
}

bool GifEncoder::Close()
{
    if (file_ && ok_) {
        BYTE trailer = 0x3B;
        WriteAll(&trailer, 1);
    }
    if (file_ && file_ != INVALID_HANDLE_VALUE) CloseHandle((HANDLE)file_);
    file_ = nullptr;
    ok_ = false;
    prev_.clear();
    buf_.clear();
    return true;
}

bool GifEncoder::Flush() { return true; }

