#include "ui.h"

#include "device.h"
#include "firmware.h"
#include "inspect.h"
#include "theme.h"

#include <d2d1.h>
#include <dwrite.h>
#include <windows.h>

#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <map>
#include <string>
#include <time.h>
#include <vector>

namespace {

template <class T>
struct Com {
    T* p = nullptr;

    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    Com(Com&& other) noexcept : p(other.p) { other.p = nullptr; }
    Com& operator=(Com&& other) noexcept {
        if (this != &other) {
            reset();
            p = other.p;
            other.p = nullptr;
        }
        return *this;
    }
    ~Com() { reset(); }

    T* operator->() const { return p; }
    T* get() const { return p; }
    T** addr() { return &p; }
    bool ok() const { return p != nullptr; }

    void reset() {
        if (p) {
            p->Release();
            p = nullptr;
        }
    }
};

struct Fonts {
    Com<IDWriteTextFormat> brand;
    Com<IDWriteTextFormat> brandSub;
    Com<IDWriteTextFormat> section;
    Com<IDWriteTextFormat> cardName;
    Com<IDWriteTextFormat> cardDesc;
    Com<IDWriteTextFormat> pill;
    Com<IDWriteTextFormat> detailName;
    Com<IDWriteTextFormat> detailDesc;
    Com<IDWriteTextFormat> fieldLabel;
    Com<IDWriteTextFormat> fieldValue;
    Com<IDWriteTextFormat> mono;
    Com<IDWriteTextFormat> emptyTitle;
    Com<IDWriteTextFormat> hintLeft;
    Com<IDWriteTextFormat> hintCenter;
    Com<IDWriteTextFormat> status;
};

Com<ID2D1Factory> g_factory;
Com<IDWriteFactory> g_dwrite;
Com<ID2D1HwndRenderTarget> g_rt;
Com<ID2D1StrokeStyle> g_roundStroke;
Fonts g_fonts;

HWND g_hwnd = nullptr;
std::vector<Device> g_devices;
std::wstring g_signature;
std::wstring g_selected;
std::wstring g_status = L"USB 枚举就绪 · 等待设备接入";

float g_width = 1180.0f;   // client size in DIP
float g_height = 760.0f;
float g_scroll = 0.0f;
float g_maxScroll = 0.0f;
int g_hover = -1;
int g_btnHover = -1;

InspectInfo g_info;
std::wstring g_infoKey;
bool g_infoDone = false;
FirmwareReport g_firm;

std::map<std::wstring, InspectInfo> g_cache;  // device key -> last reading
std::map<std::wstring, int> g_dup;            // serial -> how many handsets share it
std::map<std::wstring, HistoryEntry> g_history;  // serial -> past sightings
std::map<std::wstring, LedgerEntry> g_ledger;    // serial -> vendor / price
int g_view = 0;                                  // 0 = 设备详情, 1 = 台账汇总

void EnsureInspect();

constexpr wchar_t APP_TITLE[] = L"Quiddre Flash";
constexpr wchar_t APP_SUB[] = L"iOS & Samsung 设备工具";

D2D1_RECT_F R(float l, float t, float r, float b) { return D2D1_RECT_F{l, t, r, b}; }

float TextWidth(const std::wstring& s, float size) {
    float w = 0.0f;
    for (wchar_t c : s) {
        if (c >= 0x2E80) w += size;                 // CJK full width
        else if (c >= L'A' && c <= L'Z') w += size * 0.62f;
        else if (c == L' ') w += size * 0.30f;
        else w += size * 0.54f;
    }
    return w;
}

struct Pool {
    ID2D1RenderTarget* rt;
    std::vector<ID2D1SolidColorBrush*> brushes;

    explicit Pool(ID2D1RenderTarget* target) : rt(target) {}
    ~Pool() {
        for (auto* b : brushes) b->Release();
    }

    ID2D1SolidColorBrush* Get(D2D1_COLOR_F c) {
        ID2D1SolidColorBrush* b = nullptr;
        if (SUCCEEDED(rt->CreateSolidColorBrush(c, &b))) brushes.push_back(b);
        return b;
    }
};

void FillRect(ID2D1RenderTarget* rt, Pool& pool, D2D1_RECT_F r, D2D1_COLOR_F c) {
    rt->FillRectangle(r, pool.Get(c));
}

void FillRound(ID2D1RenderTarget* rt, Pool& pool, D2D1_RECT_F r, float rad, D2D1_COLOR_F c) {
    rt->FillRoundedRectangle(D2D1_ROUNDED_RECT{r, rad, rad}, pool.Get(c));
}

void StrokeRound(ID2D1RenderTarget* rt, Pool& pool, D2D1_RECT_F r, float rad,
                 D2D1_COLOR_F c, float width = 1.0f) {
    ID2D1SolidColorBrush* b = pool.Get(c);
    if (!b) return;
    rt->DrawRoundedRectangle(D2D1_ROUNDED_RECT{r, rad, rad}, b, width);
}

void Text(ID2D1RenderTarget* rt, Pool& pool, IDWriteTextFormat* fmt, D2D1_RECT_F r,
          D2D1_COLOR_F c, const std::wstring& s) {
    if (!fmt || s.empty()) return;
    ID2D1SolidColorBrush* b = pool.Get(c);
    if (!b) return;
    rt->DrawTextW(s.c_str(), (UINT32)s.size(), fmt, r, b,
                  D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

IDWriteTextFormat* MakeFormat(const wchar_t* family, DWRITE_FONT_WEIGHT weight, float size,
                              DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                              bool wrap = false) {
    IDWriteTextFormat* fmt = nullptr;
    if (FAILED(g_dwrite->CreateTextFormat(family, nullptr, weight,
                                          DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, size,
                                          L"zh-cn", &fmt))) {
        return nullptr;
    }
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    fmt->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    return fmt;
}

bool CreateFonts() {
    const wchar_t* ui_font = L"Microsoft YaHei UI";
    const wchar_t* mono_font = L"Consolas";

    g_fonts.brand.reset();
    g_fonts.brand.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_SEMI_BOLD, 20.0f);
    g_fonts.brandSub.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 11.0f);
    g_fonts.section.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 12.0f);
    g_fonts.cardName.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_SEMI_BOLD, 14.0f);
    g_fonts.cardDesc.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 11.0f);
    g_fonts.pill.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 11.0f,
                                DWRITE_TEXT_ALIGNMENT_CENTER);
    g_fonts.detailName.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_SEMI_BOLD, 22.0f);
    g_fonts.detailDesc.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 12.0f);
    g_fonts.fieldLabel.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 12.0f);
    g_fonts.fieldValue.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 12.0f);
    g_fonts.mono.p = MakeFormat(mono_font, DWRITE_FONT_WEIGHT_NORMAL, 12.0f);
    g_fonts.emptyTitle.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 15.0f,
                                      DWRITE_TEXT_ALIGNMENT_CENTER);
    g_fonts.hintLeft.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 12.0f,
                                    DWRITE_TEXT_ALIGNMENT_LEADING, true);
    g_fonts.hintCenter.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 12.0f,
                                      DWRITE_TEXT_ALIGNMENT_CENTER, true);
    g_fonts.status.p = MakeFormat(ui_font, DWRITE_FONT_WEIGHT_NORMAL, 11.0f);

    return g_fonts.brand.ok() && g_fonts.mono.ok() && g_fonts.hintLeft.ok();
}

void DiscardTarget() {
    g_rt.reset();
}

bool EnsureTarget() {
    if (g_rt.ok()) return true;
    if (!g_factory.ok() || !g_hwnd) return false;

    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    UINT pxW = (UINT)(rc.right - rc.left);
    UINT pxH = (UINT)(rc.bottom - rc.top);
    if (pxW == 0 || pxH == 0) return false;

    float dpi = (float)GetDpiForWindow(g_hwnd);

    D2D1_RENDER_TARGET_PROPERTIES props{};
    props.type = D2D1_RENDER_TARGET_TYPE_DEFAULT;
    props.pixelFormat = D2D1_PIXEL_FORMAT{DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE};
    props.dpiX = dpi;
    props.dpiY = dpi;
    props.usage = D2D1_RENDER_TARGET_USAGE_NONE;
    props.minLevel = D2D1_FEATURE_LEVEL_DEFAULT;

    D2D1_HWND_RENDER_TARGET_PROPERTIES hprops{};
    hprops.hwnd = g_hwnd;
    hprops.pixelSize = D2D1_SIZE_U{pxW, pxH};
    hprops.presentOptions = D2D1_PRESENT_OPTIONS_NONE;

    ID2D1HwndRenderTarget* rt = nullptr;
    if (FAILED(g_factory->CreateHwndRenderTarget(props, hprops, &rt))) return false;

    g_rt.p = rt;
    g_rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    g_rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    return true;
}

void SyncMetrics() {
    float dpi = (float)GetDpiForWindow(g_hwnd);
    RECT rc{};
    GetClientRect(g_hwnd, &rc);
    g_width = (float)(rc.right - rc.left) * 96.0f / dpi;
    g_height = (float)(rc.bottom - rc.top) * 96.0f / dpi;
}

D2D1_RECT_F CardRect(int index) {
    float top = th::HEADER_H + 16.0f + 18.0f + 10.0f;
    float y = top + index * (th::CARD_H + th::CARD_GAP) - g_scroll;
    return R(th::MARGIN, y, th::MARGIN + th::LIST_W, y + th::CARD_H);
}

D2D1_RECT_F ListViewport() {
    float top = th::HEADER_H + 16.0f + 18.0f + 10.0f;
    float bottom = g_height - th::FOOTER_H - 16.0f;
    return R(th::MARGIN, top, th::MARGIN + th::LIST_W, bottom);
}

D2D1_RECT_F DetailRect() {
    float left = th::MARGIN + th::LIST_W + th::GAP;
    float top = th::HEADER_H + 16.0f;
    float bottom = g_height - th::FOOTER_H - 16.0f;
    return R(left, top, g_width - th::MARGIN, bottom);
}

D2D1_RECT_F HeaderButton(int fromRight, float w = 72.0f) {
    float h = 32.0f;
    float y = (th::HEADER_H - h) / 2.0f;
    float right = g_width - th::MARGIN - fromRight * (w + 6.0f);
    return R(right - w, y, right, y + h);
}

D2D1_RECT_F RescanRect() { return HeaderButton(0); }
D2D1_RECT_F ExportRect() { return HeaderButton(1); }
D2D1_RECT_F BatchRect() { return HeaderButton(2); }
D2D1_RECT_F FirmwareRect() { return HeaderButton(3); }
D2D1_RECT_F ArchiveRect() { return HeaderButton(4); }
D2D1_RECT_F MarkRect() { return HeaderButton(5); }
D2D1_RECT_F SummaryRect() { return HeaderButton(6); }

D2D1_COLOR_F PillTextColor(const std::wstring& mode) {
    if (mode == L"dfu" || mode == L"recovery" || mode == L"download") return th::col(th::OK_HEX);
    if (mode == L"normal") return th::col(th::INFO_HEX);
    return th::col(th::MUTED_HEX);
}

D2D1_COLOR_F PillBackColor(const std::wstring& mode) {
    if (mode == L"dfu" || mode == L"recovery" || mode == L"download") return th::col(th::OK_HEX, 0.16f);
    if (mode == L"normal") return th::col(th::INFO_HEX, 0.16f);
    return th::col(th::SURFACE3_HEX);
}

// 44 px platform mark: rounded body plus notch (Apple) or punch hole (Samsung).
void DrawBadge(ID2D1RenderTarget* rt, Pool& pool, float x, float y, const std::wstring& platform) {
    FillRound(rt, pool, R(x, y, x + 44.0f, y + 44.0f), 10.0f, th::col(th::SURFACE3_HEX));

    D2D1_COLOR_F tint = (platform == L"Samsung") ? th::col(th::INFO_HEX) : th::col(th::ACCENT_SOFT_HEX);
    rt->DrawRoundedRectangle(
        D2D1_ROUNDED_RECT{R(x + 12.5f, y + 5.5f, x + 31.5f, y + 38.5f), 5.5f, 5.5f},
        pool.Get(tint), 1.6f);

    if (platform == L"Apple") {
        FillRound(rt, pool, R(x + 18.0f, y + 4.4f, x + 26.0f, y + 7.8f), 1.7f, tint);
    } else {
        rt->FillEllipse(D2D1_ELLIPSE{D2D1_POINT_2F{x + 22.0f, y + 9.8f}, 1.5f, 1.5f},
                        pool.Get(tint));
    }
}

void DrawLogo(ID2D1RenderTarget* rt, Pool& pool, float x, float y, float size) {
    D2D1_GRADIENT_STOP stops[2];
    stops[0].position = 0.0f;
    stops[0].color = th::col(0x7C3AED);
    stops[1].position = 1.0f;
    stops[1].color = th::col(0xA78BFA);

    ID2D1GradientStopCollection* coll = nullptr;
    if (FAILED(rt->CreateGradientStopCollection(stops, 2, &coll))) return;

    ID2D1LinearGradientBrush* brush = nullptr;
    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES lp{};
    lp.startPoint = D2D1_POINT_2F{x, y};
    lp.endPoint = D2D1_POINT_2F{x + size, y + size};
    D2D1_BRUSH_PROPERTIES bp{};
    bp.opacity = 1.0f;
    bp.transform = D2D1_MATRIX_3X2_F{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    if (FAILED(rt->CreateLinearGradientBrush(lp, bp, coll, &brush))) {
        coll->Release();
        return;
    }

    rt->FillRoundedRectangle(D2D1_ROUNDED_RECT{R(x, y, x + size, y + size), 10.0f, 10.0f}, brush);
    brush->Release();
    coll->Release();

    float cx = x + size * 0.5f;
    float cy = y + size * 0.44f;
    float radius = size * 0.20f;
    float strokeW = size * 0.088f;

    D2D1_COLOR_F white = th::col(0xFFFFFF);
    ID2D1SolidColorBrush* wb = pool.Get(white);
    if (!wb) return;

    rt->DrawEllipse(D2D1_ELLIPSE{D2D1_POINT_2F{cx, cy}, radius, radius}, wb, strokeW);

    // Lightning tail: two straight segments, round caps.
    ID2D1PathGeometry* geo = nullptr;
    ID2D1GeometrySink* sink = nullptr;
    if (SUCCEEDED(g_factory->CreatePathGeometry(&geo)) &&
        SUCCEEDED(geo->Open(&sink))) {
        sink->BeginFigure(D2D1_POINT_2F{cx + radius * 0.62f, cy + radius * 0.62f},
                          D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1_POINT_2F{cx + radius * 1.28f, cy + radius * 1.34f});
        sink->AddLine(D2D1_POINT_2F{cx + radius * 0.30f, cy + radius * 1.10f});
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        rt->DrawGeometry(geo, wb, strokeW, g_roundStroke.get());
        sink->Release();
    }
    if (geo) geo->Release();
}

void DrawHeader(ID2D1RenderTarget* rt, Pool& pool) {
    FillRect(rt, pool, R(0, 0, g_width, th::HEADER_H), th::col(th::SURFACE_HEX));
    FillRect(rt, pool, R(0, th::HEADER_H - 1, g_width, th::HEADER_H), th::col(th::BORDER_HEX));

    DrawLogo(rt, pool, th::MARGIN, (th::HEADER_H - 46.0f) / 2.0f, 46.0f);

    float btnLeft = SummaryRect().left;
    Text(rt, pool, g_fonts.brand.get(), R(84, 16, btnLeft - 20, 44),
         th::col(th::TEXT_HEX), APP_TITLE);

    std::wstring sub = APP_SUB;
    Text(rt, pool, g_fonts.brandSub.get(), R(85, 46, btnLeft - 20, 64),
         th::col(th::MUTED_HEX), sub);

    wchar_t count[64];
    if (g_devices.empty()) swprintf_s(count, L"未检测到设备");
    else swprintf_s(count, L"%zu 台设备在线", g_devices.size());

    float cw = TextWidth(count, 11.0f);
    if (btnLeft - 16.0f - cw > 84.0f) {
        Text(rt, pool, g_fonts.brandSub.get(),
             R(btnLeft - 16.0f - cw, 32, btnLeft - 16.0f, 50), th::col(th::MUTED_HEX), count);
    }

    auto pillButton = [&](D2D1_RECT_F r, int id, const wchar_t* label) {
        bool hot = g_btnHover == id;
        FillRound(rt, pool, r, 8.0f,
                  hot ? th::col(th::SURFACE2_HEX) : th::col(th::SURFACE2_HEX, 0.85f));
        StrokeRound(rt, pool, r, 8.0f,
                    hot ? th::col(th::ACCENT_HEX) : th::col(th::BORDER_HEX));
        Text(rt, pool, g_fonts.pill.get(), R(r.left, r.top + 9.0f, r.right, r.bottom),
             th::col(th::TEXT_HEX), label);
    };

    pillButton(RescanRect(), 0, L"重新扫描");
    pillButton(ExportRect(), 1, L"导出表");
    pillButton(BatchRect(), 2, L"批量验机");
    pillButton(FirmwareRect(), 3, L"固件包");
    pillButton(ArchiveRect(), 4, L"档案");
    pillButton(MarkRect(), 5, L"标记");
    pillButton(SummaryRect(), 6, g_view == 1 ? L"明细" : L"汇总");
}

float MiniPill(ID2D1RenderTarget* rt, Pool& pool, float x, float y, const std::wstring& text,
               D2D1_COLOR_F fg, D2D1_COLOR_F bg) {
    float w = TextWidth(text, 11.0f) + 14.0f;
    D2D1_RECT_F pr = R(x, y, x + w, y + 20.0f);
    FillRound(rt, pool, pr, 7.0f, bg);
    Text(rt, pool, g_fonts.pill.get(), R(pr.left, pr.top + 4.0f, pr.right, pr.bottom), fg, text);
    return x + w + 6.0f;
}

void DrawCard(ID2D1RenderTarget* rt, Pool& pool, D2D1_RECT_F r, const Device& d,
              bool selected, bool hover) {
    D2D1_COLOR_F bg = (selected || hover) ? th::col(th::SURFACE2_HEX) : th::col(th::SURFACE_HEX);
    FillRound(rt, pool, r, th::RADIUS, bg);
    StrokeRound(rt, pool, r, th::RADIUS,
                selected ? th::col(th::ACCENT_HEX) : th::col(th::BORDER_HEX));

    DrawBadge(rt, pool, r.left + 12.0f, r.top + 14.0f, d.platform);

    float pw = TextWidth(d.modeLabel, 11.0f) + 16.0f;
    D2D1_RECT_F pill = R(r.right - 10.0f - pw, r.top + 10.0f, r.right - 10.0f, r.top + 30.0f);
    FillRound(rt, pool, pill, 8.0f, PillBackColor(d.mode));
    Text(rt, pool, g_fonts.pill.get(), R(pill.left, pill.top + 5.0f, pill.right, pill.bottom),
         PillTextColor(d.mode), d.modeLabel);

    Text(rt, pool, g_fonts.cardName.get(),
         R(r.left + 68.0f, r.top + 9.0f, r.right - 22.0f - pw, r.top + 29.0f),
         th::col(th::TEXT_HEX), d.name);

    const InspectInfo* info = nullptr;
    auto it = g_cache.find(d.key());
    if (it != g_cache.end()) info = &it->second;

    std::wstring model = info && !info->model.empty() ? info->model : d.model;
    std::wstring firmware = info ? info->firmware : L"";
    std::wstring line2 = model;
    if (!firmware.empty()) line2 += (line2.empty() ? L"" : L"  ·  ") + firmware;
    if (line2.empty()) line2 = L"—";

    Text(rt, pool, g_fonts.cardDesc.get(),
         R(r.left + 68.0f, r.top + 31.0f, r.right - 14.0f, r.top + 47.0f),
         th::col(th::MUTED_HEX), line2);

    std::wstring serial = info && !info->serial.empty() ? info->serial : d.serial;
    Text(rt, pool, g_fonts.mono.get(),
         R(r.left + 68.0f, r.top + 49.0f, r.right - 14.0f, r.top + 65.0f),
         th::col(th::MUTED_HEX), serial);

    float x = r.left + 68.0f;
    float y = r.top + 70.0f;

    if (!serial.empty()) {
        auto dupIt = g_dup.find(serial);
        if (dupIt != g_dup.end() && dupIt->second > 1) {
            x = MiniPill(rt, pool, x, y, L"序列号重复", th::col(th::DANGER_HEX),
                         th::col(th::DANGER_HEX, 0.16f));
        }
    }
    if (info && !info->battery.empty()) {
        x = MiniPill(rt, pool, x, y, L"电量 " + info->battery, th::col(th::TEXT_HEX),
                     th::col(th::SURFACE3_HEX));
    }
    if (info && !info->activation.empty()) {
        bool active = info->activation == L"Activated";
        std::wstring label = active ? L"已激活" : info->activation;
        x = MiniPill(rt, pool, x, y, label, active ? th::col(th::OK_HEX) : th::col(th::WARN_HEX),
                     active ? th::col(th::OK_HEX, 0.16f) : th::col(th::WARN_HEX, 0.16f));
    }
}

void DrawList(ID2D1RenderTarget* rt, Pool& pool) {
    wchar_t title[64];
    if (g_devices.empty()) swprintf_s(title, L"已连接设备");
    else swprintf_s(title, L"已连接设备　%zu", g_devices.size());
    Text(rt, pool, g_fonts.section.get(), R(th::MARGIN, th::HEADER_H + 16, th::MARGIN + th::LIST_W, th::HEADER_H + 34),
         th::col(th::MUTED_HEX), title);

    D2D1_RECT_F view = ListViewport();
    rt->PushAxisAlignedClip(view, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    for (size_t i = 0; i < g_devices.size(); ++i) {
        D2D1_RECT_F r = CardRect((int)i);
        if (r.bottom < view.top || r.top > view.bottom) continue;
        bool selected = g_devices[i].key() == g_selected;
        DrawCard(rt, pool, r, g_devices[i], selected, g_hover == (int)i);
    }
    rt->PopAxisAlignedClip();
}

void Hairline(ID2D1RenderTarget* rt, Pool& pool, float x0, float x1, float y) {
    FillRect(rt, pool, R(x0, y, x1, y + 1.0f), th::col(th::BORDER_HEX));
}

float DrawRow(ID2D1RenderTarget* rt, Pool& pool, float x, float y, float width,
              const std::wstring& label, const std::wstring& value, bool mono = false) {
    Text(rt, pool, g_fonts.fieldLabel.get(), R(x, y, x + 104.0f, y + 20.0f),
         th::col(th::MUTED_HEX), label);
    Text(rt, pool, mono ? g_fonts.mono.get() : g_fonts.fieldValue.get(),
         R(x + 120.0f, y, x + width, y + 20.0f), th::col(th::TEXT_HEX), value);
    return y + 21.0f;
}

// Does the picked bundle belong to the handset on screen?
std::wstring MatchNote(const Device* dev, bool& bad, bool& unknown) {
    bad = false;
    unknown = false;

    std::wstring target;
    if (!g_info.model.empty()) target = g_info.model;
    else if (dev && !dev->model.empty()) target = dev->model;

    if (target.empty()) {
        unknown = true;
        return L"设备型号未知，无法比对";
    }
    if (g_firm.models.empty()) {
        unknown = true;
        return L"包里没有型号信息";
    }
    for (const auto& m : g_firm.models) {
        if (m == target || m.find(target) != std::wstring::npos ||
            target.find(m) != std::wstring::npos) {
            return L"型号匹配 " + m;
        }
    }

    std::wstring all;
    for (const auto& m : g_firm.models) {
        if (!all.empty()) all += L" / ";
        all += m;
    }
    bad = true;
    return L"型号不符，包是 " + all;
}

void DrawDetail(ID2D1RenderTarget* rt, Pool& pool) {
    D2D1_RECT_F panel = DetailRect();
    FillRound(rt, pool, panel, th::RADIUS, th::col(th::SURFACE_HEX));
    StrokeRound(rt, pool, panel, th::RADIUS, th::col(th::BORDER_HEX));

    rt->PushAxisAlignedClip(panel, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    const Device* dev = nullptr;
    for (const auto& d : g_devices) {
        if (d.key() == g_selected) {
            dev = &d;
            break;
        }
    }

    float x = panel.left + th::PAD;
    float width = (panel.right - th::PAD) - x;

    if (!dev) {
        float mid = (panel.top + panel.bottom) / 2.0f;
        Text(rt, pool, g_fonts.emptyTitle.get(), R(x, mid - 30, x + width, mid - 4),
             th::col(th::TEXT_HEX), L"未检测到设备");
        Text(rt, pool, g_fonts.hintCenter.get(), R(x, mid - 2, x + width, mid + 44),
             th::col(th::MUTED_HEX),
             L"用数据线连接 iPhone 或 Galaxy 设备后会自动出现。\nDFU / 恢复模式 / Download 模式同样可以识别。");
        rt->PopAxisAlignedClip();
        return;
    }

    float y = panel.top + 22.0f;
    Text(rt, pool, g_fonts.detailName.get(), R(x, y, x + width, y + 30),
         th::col(th::TEXT_HEX), dev->name);
    y += 32.0f;
    Text(rt, pool, g_fonts.detailDesc.get(), R(x, y, x + width, y + 18),
         th::col(th::MUTED_HEX), dev->desc.empty() ? L"—" : dev->desc);
    y += 26.0f;

    auto section = [&](const wchar_t* name) {
        Text(rt, pool, g_fonts.section.get(), R(x, y, x + width, y + 18),
             th::col(th::MUTED_HEX), name);
        y += 19.0f;
        Hairline(rt, pool, x, x + width, y);
        y += 8.0f;
    };

    section(L"基本信息");
    y = DrawRow(rt, pool, x, y, width, L"平台", dev->platform);
    y = DrawRow(rt, pool, x, y, width, L"设备名称", dev->name);
    if (!dev->model.empty())
        y = DrawRow(rt, pool, x, y, width, L"型号标识", dev->model, true);
    y = DrawRow(rt, pool, x, y, width, L"当前模式", dev->modeLabel);
    y = DrawRow(rt, pool, x, y, width, L"序列号", dev->serial, true);

    y += 10.0f;
    section(L"连接信息");
    wchar_t vpid[64];
    swprintf_s(vpid, L"%04X / %04X", dev->vid, dev->pid);
    y = DrawRow(rt, pool, x, y, width, L"VID / PID", vpid, true);
    y = DrawRow(rt, pool, x, y, width, L"设备描述", dev->desc.empty() ? L"—" : dev->desc);
    y = DrawRow(rt, pool, x, y, width, L"端口位置", dev->location.empty() ? L"—" : dev->location, true);
    y = DrawRow(rt, pool, x, y, width, L"连接方式", L"USB");

    y += 10.0f;
    section(L"当前可执行操作");

    std::wstring caps;
    for (const auto& c : dev->capabilities()) {
        if (!caps.empty()) caps += L"、";
        caps += c;
    }
    y = DrawRow(rt, pool, x, y, width, L"能力", caps);

    std::wstring note;
    if (dev->mode == L"dfu") note = L"设备处于 DFU，屏幕无显示，属正常状态。";
    else if (dev->mode == L"recovery") note = L"设备处于恢复模式，可按组合键退出或进入刷机流程。";
    else if (dev->mode == L"download") note = L"设备处于 Download 模式，可直接进入固件刷写流程。";
    else note = L"正常模式仅可读取信息，刷机需先进入低层模式。";

    Text(rt, pool, g_fonts.hintLeft.get(), R(x, y + 4, x + width, y + 32),
         th::col(th::MUTED_HEX), note);

    y += 34.0f;
    section(L"验机信息");

    auto pick = [](const std::wstring& v) -> std::wstring { return v.empty() ? L"—" : v; };
    y = DrawRow(rt, pool, x, y, width, L"型号", pick(g_info.model), true);
    y = DrawRow(rt, pool, x, y, width, L"序列号",
                pick(g_info.serial.empty() ? dev->serial : g_info.serial), true);
    y = DrawRow(rt, pool, x, y, width, L"固件版本", pick(g_info.firmware), true);
    y = DrawRow(rt, pool, x, y, width, L"电量", pick(g_info.battery));
    y = DrawRow(rt, pool, x, y, width, L"激活状态", pick(g_info.activation));
    y = DrawRow(rt, pool, x, y, width, L"读取来源", pick(g_info.source));

    {
        std::wstring serial = g_info.serial.empty() ? dev->serial : g_info.serial;
        std::wstring hist = L"—";
        if (!serial.empty()) {
            auto hit = g_history.find(serial);
            if (hit == g_history.end()) {
                hist = L"首次出现";
            } else {
                hist = L"档案 " + std::to_wstring(hit->second.count) + L" 次 · 最近 " +
                       hit->second.last.substr(0, 10);
            }
        }
        y = DrawRow(rt, pool, x, y, width, L"历史", hist, true);

        std::wstring ledger = L"未标记";
        auto lit = g_ledger.find(serial);
        if (!serial.empty() && lit != g_ledger.end()) {
            std::wstring v = lit->second.vendor;
            std::wstring p = lit->second.price;
            if (!v.empty() && !p.empty()) ledger = v + L" · ¥" + p;
            else if (!v.empty()) ledger = v;
            else if (!p.empty()) ledger = L"¥" + p;
            else ledger = L"已标记（无供应商）";
        }
        y = DrawRow(rt, pool, x, y, width, L"台账", ledger);
    }

    if (g_firm.ok) {
        D2D1_RECT_F bar = R(panel.left + 14.0f, panel.bottom - 58.0f,
                            panel.right - 14.0f, panel.bottom - 14.0f);
        FillRound(rt, pool, bar, 8.0f, th::col(th::SURFACE2_HEX));
        StrokeRound(rt, pool, bar, 8.0f, th::col(th::ACCENT_HEX, 0.55f));

        wchar_t size[64];
        swprintf_s(size, L"%.1f MB", (double)g_firm.size / 1048576.0);
        std::wstring top = g_firm.kind + L"　" + size + L"　" + g_firm.verdict;
        Text(rt, pool, g_fonts.fieldValue.get(),
             R(bar.left + 12.0f, bar.top + 6.0f, bar.right - 12.0f, bar.top + 24.0f),
             th::col(th::TEXT_HEX), top);
        bool bad = false, unknown = false;
        std::wstring note = MatchNote(dev, bad, unknown);
        std::wstring line2 = note + L"　SHA256 " + g_firm.sha256.substr(0, 12);
        D2D1_COLOR_F tone = bad ? th::col(th::WARN_HEX)
                                : unknown ? th::col(th::MUTED_HEX) : th::col(th::OK_HEX);
        Text(rt, pool, g_fonts.fieldValue.get(),
             R(bar.left + 12.0f, bar.top + 24.0f, bar.right - 12.0f, bar.bottom), tone, line2);
    }

    rt->PopAxisAlignedClip();
}

void DrawFooter(ID2D1RenderTarget* rt, Pool& pool) {
    float top = g_height - th::FOOTER_H;
    FillRect(rt, pool, R(0, top, g_width, g_height), th::col(th::SURFACE_HEX));
    FillRect(rt, pool, R(0, top, g_width, top + 1), th::col(th::BORDER_HEX));

    Text(rt, pool, g_fonts.status.get(), R(th::MARGIN + 4, top + 9, g_width / 2, top + 28),
         th::col(th::MUTED_HEX), g_status);

    std::wstring version = L"Quiddre Flash 1.6.0";
    float vw = TextWidth(version, 11.0f);
    Text(rt, pool, g_fonts.status.get(), R(g_width - 24 - vw, top + 9, g_width - 24, top + 28),
         th::col(th::MUTED_HEX), version);
}

// ---------------------------------------------------------------------------
// Vendor roll-up: who sold what, at what price, how much of it came back
// with a known-cloned serial.
// ---------------------------------------------------------------------------
void DrawSummary(ID2D1RenderTarget* rt, Pool& pool) {
    D2D1_RECT_F panel = DetailRect();
    FillRound(rt, pool, panel, th::RADIUS, th::col(th::SURFACE_HEX));
    StrokeRound(rt, pool, panel, th::RADIUS, th::col(th::BORDER_HEX));

    LedgerSummary sum = SummarizeLedger();

    float x = panel.left + th::PAD;
    float width = (panel.right - th::PAD) - x;
    float y = panel.top + 22.0f;

    Text(rt, pool, g_fonts.detailName.get(), R(x, y, x + width, y + 30),
         th::col(th::TEXT_HEX), L"按供应商汇总");
    y += 34.0f;

    wchar_t sub[160];
    swprintf_s(sub, L"%d 台已记账 · %zu 个供应商 · %d 台只验过没记账", sum.totalUnits,
               sum.vendors.size(), sum.unmarked);
    Text(rt, pool, g_fonts.detailDesc.get(), R(x, y, x + width, y + 18),
         th::col(th::MUTED_HEX), sub);
    y += 30.0f;

    if (sum.vendors.empty()) {
        Text(rt, pool, g_fonts.hintLeft.get(), R(x, y + 10, x + width, y + 80),
             th::col(th::MUTED_HEX),
             L"台账还是空的。插上设备、选中它，点顶部「标记」把供应商和收机价记下来，这里就会自动汇总。");
        return;
    }

    std::vector<std::pair<std::wstring, VendorStat>> rows;
    for (const auto& kv : sum.vendors) rows.push_back(kv);
    std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
        return a.second.units > b.second.units;
    });

    float c1 = x;
    float c2 = x + 240.0f;
    float c3 = x + 306.0f;
    float c4 = x + 390.0f;
    float c5 = x + 500.0f;

    auto cell = [&](float cx, float cw, const std::wstring& v, D2D1_COLOR_F color, bool mono) {
        Text(rt, pool, mono ? g_fonts.mono.get() : g_fonts.fieldValue.get(), R(cx, y, cx + cw, y + 20),
             color, v);
    };

    cell(c1, 236.0f, L"供应商", th::col(th::MUTED_HEX), false);
    cell(c2, 60.0f, L"台数", th::col(th::MUTED_HEX), false);
    cell(c3, 78.0f, L"重号", th::col(th::MUTED_HEX), false);
    cell(c4, 104.0f, L"均价", th::col(th::MUTED_HEX), false);
    cell(c5, 120.0f, L"最近", th::col(th::MUTED_HEX), false);
    y += 22.0f;
    Hairline(rt, pool, x, x + width, y);
    y += 10.0f;

    int shown = 0;
    for (const auto& r : rows) {
        if (y + 28.0f > panel.bottom - 70.0f) break;
        const VendorStat& st = r.second;
        std::wstring name = r.first.empty() ? L"（未填供应商）" : r.first;

        cell(c1, 236.0f, name, th::col(th::TEXT_HEX), false);
        cell(c2, 60.0f, std::to_wstring(st.units), th::col(th::INFO_HEX), true);

        std::wstring dupText = st.dupUnits > 0 ? std::to_wstring(st.dupUnits) : L"—";
        cell(c3, 78.0f, dupText,
             st.dupUnits > 0 ? th::col(th::DANGER_HEX) : th::col(th::MUTED_HEX), true);

        std::wstring price = L"—";
        if (st.priced > 0) {
            wchar_t buf[48];
            swprintf_s(buf, L"¥%.0f", st.priceSum / st.priced);
            price = buf;
        }
        cell(c4, 104.0f, price, th::col(th::TEXT_HEX), true);
        cell(c5, 200.0f, st.last.empty() ? L"—" : st.last.substr(0, 10), th::col(th::MUTED_HEX), true);

        y += 28.0f;
        ++shown;
    }

    if (shown < (int)rows.size()) {
        wchar_t more[64];
        swprintf_s(more, L"还有 %d 个供应商未显示（窗口拉高可看更多）", (int)rows.size() - shown);
        Text(rt, pool, g_fonts.section.get(), R(x, y + 8, x + width, y + 28),
             th::col(th::MUTED_HEX), more);
        y += 30.0f;
    }

    // footer of the panel: total spend
    double spend = 0.0;
    int pricedTotal = 0;
    for (const auto& r : rows) {
        spend += r.second.priceSum;
        pricedTotal += r.second.priced;
    }
    wchar_t total[160];
    swprintf_s(total, L"合计 %d 台 · 已记价 %d 台 · 总成本 ¥%.0f", sum.totalUnits, pricedTotal, spend);
    Text(rt, pool, g_fonts.fieldValue.get(),
         R(x, panel.bottom - 46.0f, x + width, panel.bottom - 22.0f), th::col(th::MUTED_HEX), total);
}

void DrawAll() {
    if (!EnsureTarget()) return;

    SyncMetrics();
    EnsureInspect();
    g_rt->BeginDraw();
    g_rt->SetTransform(D2D1_MATRIX_3X2_F{1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f});

    Pool pool(g_rt.get());
    g_rt->Clear(th::col(th::BG_HEX));

    DrawHeader(g_rt.get(), pool);
    DrawList(g_rt.get(), pool);
    if (g_view == 1) DrawSummary(g_rt.get(), pool);
    else DrawDetail(g_rt.get(), pool);
    DrawFooter(g_rt.get(), pool);

    HRESULT hr = g_rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) DiscardTarget();
}

const Device* SelectedDevice() {
    for (const auto& d : g_devices) {
        if (d.key() == g_selected) return &d;
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Ledger prompt: a small native window with real EDIT controls. Text input,
// IME and paste are the one thing worth delegating to the system rather than
// drawing by hand.
// ---------------------------------------------------------------------------
constexpr wchar_t MARK_CLASS[] = L"QuiddreFlashMarkDlg";
constexpr int MK_VENDOR = 2100;
constexpr int MK_PRICE = 2101;
constexpr int MK_NOTE = 2102;
constexpr int MK_OK = 2103;
constexpr int MK_CANCEL = 2104;

bool g_markClassReg = false;
bool g_markOk = false;
std::wstring g_mkVendor;
std::wstring g_mkPrice;
std::wstring g_mkNote;
std::wstring g_mkTitle;

std::wstring ReadEdit(HWND dlg, int id) {
    wchar_t buf[512]{};
    GetWindowTextW(GetDlgItem(dlg, id), buf, 511);
    std::wstring s = buf;
    // trim both ends so a stray space does not become a distinct vendor
    while (!s.empty() && (s.back() == L' ' || s.back() == L'\r' || s.back() == L'\n')) s.pop_back();
    std::size_t start = 0;
    while (start < s.size() && (s[start] == L' ' || s[start] == L'\r' || s[start] == L'\n')) ++start;
    return s.substr(start);
}

LRESULT CALLBACK MarkProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND: {
        int id = (int)LOWORD(wp);
        if (id == MK_OK) {
            g_mkVendor = ReadEdit(w, MK_VENDOR);
            g_mkPrice = ReadEdit(w, MK_PRICE);
            g_mkNote = ReadEdit(w, MK_NOTE);
            if (g_mkNote.size() > 200) g_mkNote.resize(200);
            g_markOk = true;
            DestroyWindow(w);
            return 0;
        }
        if (id == MK_CANCEL) {
            DestroyWindow(w);
            return 0;
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(w);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            DestroyWindow(w);
            return 0;
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

bool RunMarkDialog(HWND parent, const std::wstring& title, const LedgerEntry& seed) {
    if (!g_markClassReg) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = MarkProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = MARK_CLASS;
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        g_markClassReg = true;
    }

    g_markOk = false;
    g_mkVendor = seed.vendor;
    g_mkPrice = seed.price;
    g_mkNote = seed.note;

    RECT pr{};
    GetWindowRect(parent, &pr);
    int ww = 560, wh = 300;
    int wx = pr.left + ((pr.right - pr.left) - ww) / 2;
    int wy = pr.top + ((pr.bottom - pr.top) - wh) / 2;

    HWND dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, MARK_CLASS, title.c_str(),
                               WS_POPUP | WS_CAPTION | WS_SYSMENU, wx, wy, ww, wh, parent,
                               nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!dlg) return false;

    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);

    auto label = [&](const wchar_t* text, int y) {
        HWND s = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE, 22, y + 6, 90, 20,
                                 dlg, nullptr, nullptr, nullptr);
        SendMessageW(s, WM_SETFONT, (WPARAM)font, TRUE);
    };
    auto edit = [&](int id, int y, int hgt, const std::wstring& init, bool multi) {
        HWND e = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", init.c_str(),
                                 WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | (multi ? ES_MULTILINE : 0),
                                 118, y, 400, hgt, dlg, (HMENU)(INT_PTR)id, nullptr, nullptr);
        SendMessageW(e, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(e, EM_SETSEL, 0, -1);
        return e;
    };
    auto button = [&](const wchar_t* text, int id, int x, int y, bool def) {
        HWND b = CreateWindowExW(0, L"BUTTON", text,
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP |
                                     (def ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON),
                                 x, y, 110, 32, dlg, (HMENU)(INT_PTR)id, nullptr, nullptr);
        SendMessageW(b, WM_SETFONT, (WPARAM)font, TRUE);
        return b;
    };

    label(L"供应商", 20);
    edit(MK_VENDOR, 16, 26, seed.vendor, false);
    label(L"收机价", 60);
    edit(MK_PRICE, 56, 26, seed.price, false);
    label(L"备注", 100);
    edit(MK_NOTE, 96, 72, seed.note, true);
    button(L"保存", MK_OK, 288, 186, true);
    button(L"取消", MK_CANCEL, 408, 186, false);

    ShowWindow(dlg, SW_SHOW);
    EnableWindow(parent, FALSE);
    SetFocus(GetDlgItem(dlg, MK_VENDOR));

    MSG msg{};
    while (IsWindow(dlg) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(dlg, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }

    EnableWindow(parent, TRUE);
    SetForegroundWindow(parent);
    return g_markOk;
}

void DoMark() {
    const Device* dev = SelectedDevice();
    if (!dev) {
        g_status = L"先选一台设备";
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }

    std::wstring serial = g_infoDone && g_infoKey == dev->key() && !g_info.serial.empty()
                              ? g_info.serial
                              : dev->serial;
    if (serial.empty()) {
        g_status = L"这台读不到序列号，记账无法对上机器";
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }

    LedgerEntry seed;
    auto it = g_ledger.find(serial);
    if (it != g_ledger.end()) seed = it->second;

    std::wstring title = L"标记 · " + dev->name + L" · " + serial;
    if (!RunMarkDialog(g_hwnd, title, seed)) return;

    LedgerEntry e;
    e.vendor = g_mkVendor;
    e.price = g_mkPrice;
    e.note = g_mkNote;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t stamp[32];
    swprintf_s(stamp, L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    e.when = stamp;

    if (SaveLedgerEntry(serial, e)) {
        g_ledger = LoadLedger();
        g_status = e.vendor.empty() ? L"已保存备注" : L"已记台账 · " + e.vendor;
    } else {
        g_status = L"台账写入失败";
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

// Runs once per selection: reading a handset costs a few hundred milliseconds.
void EnsureInspect() {
    const Device* dev = SelectedDevice();
    std::wstring key = dev ? dev->key() : L"";
    if (g_infoDone && key == g_infoKey) return;

    g_infoKey = key;
    g_infoDone = true;
    g_info = InspectInfo{};
    if (!dev) return;

    auto it = g_cache.find(key);
    if (it != g_cache.end()) {
        g_info = it->second;
        return;
    }

    if (dev->mode != L"normal") {
        g_info.source = L"低层模式下不可读，正常模式才可";
        return;
    }
    g_info = dev->platform == L"Apple" ? InspectApple(dev->serial) : InspectPortable(dev->name);
}

// One pass over every handset: read once, cache, then flag shared serials.
void DoBatch() {
    if (g_devices.empty()) {
        g_status = L"没有设备可验";
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }

    g_cache.clear();
    g_dup.clear();
    std::size_t read = 0;

    for (std::size_t i = 0; i < g_devices.size(); ++i) {
        const Device& d = g_devices[i];
        wchar_t msg[192];
        swprintf_s(msg, L"正在读取 %zu/%zu · %ls", i + 1, g_devices.size(), d.name.c_str());
        g_status = msg;
        InvalidateRect(g_hwnd, nullptr, FALSE);
        UpdateWindow(g_hwnd);

        InspectInfo info;
        if (d.mode != L"normal") {
            info.source = L"低层模式下不可读";
        } else {
            info = d.platform == L"Apple" ? InspectApple(d.serial) : InspectPortable(d.name);
        }
        if (info.ok) ++read;
        g_cache[d.key()] = info;
    }

    for (const auto& d : g_devices) {
        auto it = g_cache.find(d.key());
        if (it == g_cache.end()) continue;
        std::wstring s = it->second.serial.empty() ? d.serial : it->second.serial;
        if (!s.empty()) g_dup[s] += 1;
    }

    std::size_t groups = 0;
    for (const auto& kv : g_dup) {
        if (kv.second > 1) ++groups;
    }

    wchar_t done[192];
    if (groups > 0) {
        swprintf_s(done, L"验机完成 · %zu 台读到信息 · %zu 组序列号重复", read, groups);
    } else {
        swprintf_s(done, L"验机完成 · %zu 台读到信息", read);
    }
    g_status = done;
    g_infoDone = false;

    AppendArchive(g_devices, g_cache, g_dup);
    g_history = LoadHistory();

    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void DoExport() {
    if (g_devices.empty()) {
        g_status = L"没有可导出的设备";
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }

    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t path[MAX_PATH] = L"";
    swprintf_s(path, L"QuiddreFlash_验机表_%04d%02d%02d_%02d%02d.csv", st.wYear, st.wMonth,
               st.wDay, st.wHour, st.wMinute);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"CSV 表格 (*.csv)\0*.csv\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"csv";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    g_status = L"正在读取设备信息…";
    InvalidateRect(g_hwnd, nullptr, FALSE);
    UpdateWindow(g_hwnd);

    std::size_t rows = WriteInspectionCsv(path, g_devices, &g_cache, &g_dup);
    if (rows == 0) {
        g_status = L"导出失败";
    } else {
        wchar_t msg[128];
        swprintf_s(msg, L"已导出 %zu 台设备的验机表", rows);
        g_status = msg;
    }
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void DoPickFirmware() {
    wchar_t path[MAX_PATH] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter =
        L"固件包 (*.tar.md5;*.tar;*.ipsw;*.zip)\0*.tar.md5;*.tar;*.ipsw;*.zip\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;

    g_status = L"正在校验固件包…";
    InvalidateRect(g_hwnd, nullptr, FALSE);
    UpdateWindow(g_hwnd);

    g_firm = InspectFirmware(path);
    g_status = g_firm.kind + L" · " + g_firm.verdict;
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

void ClampScroll() {
    float viewH = ListViewport().bottom - ListViewport().top;
    float contentH = g_devices.empty() ? 0.0f
                                       : g_devices.size() * (th::CARD_H + th::CARD_GAP) - th::CARD_GAP;
    g_maxScroll = contentH > viewH ? contentH - viewH : 0.0f;
    if (g_scroll > g_maxScroll) g_scroll = g_maxScroll;
    if (g_scroll < 0.0f) g_scroll = 0.0f;
}

}  // namespace

namespace ui {

bool Create(HWND hwnd) {
    g_hwnd = hwnd;

    if (!g_factory.ok()) {
        D2D1_FACTORY_OPTIONS opts{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory),
                                     &opts, (void**)g_factory.addr()))) {
            return false;
        }
    }

    if (!g_dwrite.ok()) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       (IUnknown**)g_dwrite.addr()))) {
            return false;
        }
    }

    if (!g_roundStroke.ok()) {
        D2D1_STROKE_STYLE_PROPERTIES sp{};
        sp.startCap = D2D1_CAP_STYLE_ROUND;
        sp.endCap = D2D1_CAP_STYLE_ROUND;
        sp.dashCap = D2D1_CAP_STYLE_ROUND;
        sp.lineJoin = D2D1_LINE_JOIN_ROUND;
        g_factory->CreateStrokeStyle(sp, nullptr, 0, g_roundStroke.addr());
    }

    if (!CreateFonts()) return false;
    return EnsureTarget();
}

void Destroy() {
    g_fonts = Fonts{};
    g_roundStroke.reset();
    g_rt.reset();
    g_dwrite.reset();
    g_factory.reset();
}

void Paint(HWND hwnd) {
    (void)hwnd;
    DrawAll();
}

void Resize() { SyncMetrics(); }

bool RebuildTarget(HWND hwnd) {
    (void)hwnd;
    DiscardTarget();
    return EnsureTarget();
}

void Refresh(HWND hwnd, bool force) {
    static bool histLoaded = false;
    if (!histLoaded) {
        histLoaded = true;
        g_history = LoadHistory();
        g_ledger = LoadLedger();
    }



    std::vector<Device> devices = ClassifyDevices(EnumerateUsbNodes());
    std::wstring sig = DeviceSignature(devices);

    bool changed = force || sig != g_signature || devices.size() != g_devices.size();
    if (!changed) return;

    g_devices = std::move(devices);
    g_signature = sig;

    bool stillThere = false;
    for (const auto& d : g_devices) {
        if (d.key() == g_selected) {
            stillThere = true;
            break;
        }
    }
    if (!stillThere) g_selected = g_devices.empty() ? L"" : g_devices.front().key();

    ClampScroll();

    if (g_devices.empty()) {
        g_status = L"USB 枚举就绪 · 等待设备接入";
    } else {
        std::wstring modes;
        std::vector<std::wstring> seen;
        for (const auto& d : g_devices) {
            bool dup = false;
            for (const auto& s : seen) {
                if (s == d.modeLabel) dup = true;
            }
            if (dup) continue;
            seen.push_back(d.modeLabel);
            if (!modes.empty()) modes += L" · ";
            modes += d.modeLabel;
        }
        g_status = L"USB 枚举就绪 · " + modes;
    }

    InvalidateRect(hwnd, nullptr, FALSE);
}

void MouseMove(HWND hwnd, int px, int py) {
    (void)hwnd;
    float dpi = (float)GetDpiForWindow(g_hwnd);
    float x = px * 96.0f / dpi;
    float y = py * 96.0f / dpi;

    auto hit = [&](D2D1_RECT_F r) {
        return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
    };
    int btn = -1;
    if (hit(RescanRect())) btn = 0;
    else if (hit(ExportRect())) btn = 1;
    else if (hit(BatchRect())) btn = 2;
    else if (hit(FirmwareRect())) btn = 3;
    else if (hit(ArchiveRect())) btn = 4;
    else if (hit(MarkRect())) btn = 5;
    else if (hit(SummaryRect())) btn = 6;
    if (btn != g_btnHover) {
        g_btnHover = btn;
        InvalidateRect(g_hwnd, nullptr, FALSE);
    }

    int hover = -1;
    D2D1_RECT_F view = ListViewport();
    if (x >= view.left && x <= view.right && y >= view.top && y <= view.bottom) {
        for (size_t i = 0; i < g_devices.size(); ++i) {
            D2D1_RECT_F r = CardRect((int)i);
            if (y >= r.top && y <= r.bottom) {
                hover = (int)i;
                break;
            }
        }
    }
    if (hover != g_hover) {
        g_hover = hover;
        InvalidateRect(g_hwnd, nullptr, FALSE);
    }
}

void MouseLeave(HWND hwnd) {
    if (g_hover != -1 || g_btnHover != -1) {
        g_hover = -1;
        g_btnHover = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

void LeftDown(HWND hwnd, int px, int py) {
    float dpi = (float)GetDpiForWindow(g_hwnd);
    float x = px * 96.0f / dpi;
    float y = py * 96.0f / dpi;

    D2D1_RECT_F rescan = RescanRect();
    if (x >= rescan.left && x <= rescan.right && y >= rescan.top && y <= rescan.bottom) {
        g_infoDone = false;
        Refresh(hwnd, true);
        return;
    }

    D2D1_RECT_F exportBtn = ExportRect();
    if (x >= exportBtn.left && x <= exportBtn.right && y >= exportBtn.top &&
        y <= exportBtn.bottom) {
        DoExport();
        return;
    }

    D2D1_RECT_F batchBtn = BatchRect();
    if (x >= batchBtn.left && x <= batchBtn.right && y >= batchBtn.top &&
        y <= batchBtn.bottom) {
        DoBatch();
        return;
    }

    D2D1_RECT_F fwBtn = FirmwareRect();
    if (x >= fwBtn.left && x <= fwBtn.right && y >= fwBtn.top && y <= fwBtn.bottom) {
        DoPickFirmware();
        return;
    }

    D2D1_RECT_F sumBtn = SummaryRect();
    if (x >= sumBtn.left && x <= sumBtn.right && y >= sumBtn.top && y <= sumBtn.bottom) {
        g_view = g_view == 1 ? 0 : 1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    D2D1_RECT_F markBtn = MarkRect();
    if (x >= markBtn.left && x <= markBtn.right && y >= markBtn.top && y <= markBtn.bottom) {
        DoMark();
        return;
    }

    D2D1_RECT_F arcBtn = ArchiveRect();
    if (x >= arcBtn.left && x <= arcBtn.right && y >= arcBtn.top && y <= arcBtn.bottom) {
        std::wstring path = ArchivePath();
        if (path.empty()) {
            g_status = L"档案目录不可用";
        } else {
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                std::vector<Device> none;
                AppendArchive(none, g_cache, g_dup);
            }
            ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            g_status = L"已打开档案 · 首次可能要先选打开方式（勾选始终即可）";
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    D2D1_RECT_F view = ListViewport();
    if (x >= view.left && x <= view.right && y >= view.top && y <= view.bottom) {
        for (size_t i = 0; i < g_devices.size(); ++i) {
            D2D1_RECT_F r = CardRect((int)i);
            if (y >= r.top && y <= r.bottom) {
                g_selected = g_devices[i].key();
                InvalidateRect(hwnd, nullptr, FALSE);
                return;
            }
        }
    }
}

void Wheel(HWND hwnd, int delta) {
    if (g_maxScroll <= 0.0f) return;
    g_scroll -= (float)delta / (float)WHEEL_DELTA * 60.0f;
    if (g_scroll < 0.0f) g_scroll = 0.0f;
    if (g_scroll > g_maxScroll) g_scroll = g_maxScroll;
    InvalidateRect(hwnd, nullptr, FALSE);
}

}  // namespace ui


