#include "display_viewport.h"
#include "core/logger.h"
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainterPath>
#include <QPaintEvent>
#include <QResizeEvent>
#include <QThread>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#include <QRhiWidget>
#include <rhi/qrhi.h>
#include <rhi/qrhi_platform.h>
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#endif

namespace {

uint32_t qtKeyToKeysym(int key) {
    switch (key) {
        case Qt::Key_Up:         return 0xff52; // XK_Up
        case Qt::Key_Down:       return 0xff54; // XK_Down
        case Qt::Key_Left:       return 0xff51; // XK_Left
        case Qt::Key_Right:      return 0xff53; // XK_Right
        case Qt::Key_Backspace:  return 0xff08; // XK_BackSpace
        case Qt::Key_Tab:        return 0xff09; // XK_Tab
        case Qt::Key_Return:
        case Qt::Key_Enter:      return 0xff0d; // XK_Return
        case Qt::Key_Escape:
        case Qt::Key_Back:       return 0xff1b; // XK_Escape -> KEY_BACK
        case Qt::Key_Delete:     return 0xffff; // XK_Delete
        case Qt::Key_Shift:      return 0xffe1; // XK_Shift_L
        case Qt::Key_CapsLock:   return 0xffe5; // XK_Caps_Lock
        case Qt::Key_VolumeUp:   return 0x1008ff13;
        case Qt::Key_VolumeDown: return 0x1008ff11;
        case Qt::Key_PowerOff:   return 0x1008ff2a;
        case Qt::Key_Home:       return 0xff50;
        case Qt::Key_Menu:       return 0xff67;
        default:
            if (key >= 0x20 && key <= 0x7e) {
                return static_cast<uint32_t>(key);
            }
            return 0;
    }
}

#ifdef _WIN32

template <typename T>
void safeRelease(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

using PfnD3DCompile = HRESULT(WINAPI*)(LPCVOID pSrcData, SIZE_T SrcDataSize,
                                       LPCSTR pSourceName,
                                       const D3D_SHADER_MACRO* pDefines,
                                       ID3DInclude* pInclude,
                                       LPCSTR pEntrypoint, LPCSTR pTarget,
                                       UINT Flags1, UINT Flags2,
                                       ID3DBlob** ppCode, ID3DBlob** ppErrorMsgs);

PfnD3DCompile loadD3DCompile() {
    static PfnD3DCompile fn = []() -> PfnD3DCompile {
        const wchar_t* names[] = {L"d3dcompiler_47.dll", L"d3dcompiler_43.dll"};
        for (const wchar_t* n : names) {
            if (HMODULE mod = LoadLibraryW(n)) {
                if (auto p = reinterpret_cast<PfnD3DCompile>(GetProcAddress(mod, "D3DCompile"))) {
                    return p;
                }
            }
        }
        return nullptr;
    }();
    return fn;
}

struct alignas(16) FrameGenConstants {
    float widgetW;
    float widgetH;
    float phoneX;
    float phoneY;
    float phoneW;
    float phoneH;
    float texW;
    float texH;
    float radiusPx;
    float borderPx;
    float alphaT;
    float flipY;
    float borderless;
    float frameGenOn;
    float pad0;
    float pad1;
    float bgColor[4];
    float bezelColor[4];
};
static_assert(sizeof(FrameGenConstants) == 96, "Constant buffer must be 16-byte aligned");

const char* kFullscreenVsSrc = R"(
struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};
VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 pos = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? -3.0 : 1.0);
    o.pos = float4(pos, 0.0, 1.0);
    o.uv = float2((pos.x + 1.0) * 0.5, (1.0 - pos.y) * 0.5);
    return o;
}
)";

const char* kMotionFlowPsSrc = R"(
cbuffer Params : register(b0) {
    float widgetW, widgetH, phoneX, phoneY;
    float phoneW, phoneH, texW, texH;
    float radiusPx, borderPx, alphaT, flipY;
    float borderless, frameGenOn, pad0, pad1;
    float4 bgColor;
    float4 bezelColor;
};
Texture2D<float4> texPrev : register(t0);
Texture2D<float4> texCurr : register(t1);
SamplerState linSamp : register(s0);

static float lumaDiff(float3 a, float3 b) {
    return dot(abs(a - b), float3(0.299, 0.587, 0.114));
}

static float patchSad(float2 uv, float2 deltaUv, float2 st) {
    float2 o1 = float2(3.0 * st.x, 0.0);
    float2 o2 = float2(0.0, 3.0 * st.y);
    float s = lumaDiff(texPrev.SampleLevel(linSamp, uv, 0).rgb,
                       texCurr.SampleLevel(linSamp, uv + deltaUv, 0).rgb);
    s += lumaDiff(texPrev.SampleLevel(linSamp, uv + o1, 0).rgb,
                  texCurr.SampleLevel(linSamp, uv + o1 + deltaUv, 0).rgb);
    s += lumaDiff(texPrev.SampleLevel(linSamp, uv - o1, 0).rgb,
                  texCurr.SampleLevel(linSamp, uv - o1 + deltaUv, 0).rgb);
    s += lumaDiff(texPrev.SampleLevel(linSamp, uv + o2, 0).rgb,
                  texCurr.SampleLevel(linSamp, uv + o2 + deltaUv, 0).rgb);
    s += lumaDiff(texPrev.SampleLevel(linSamp, uv - o2, 0).rgb,
                  texCurr.SampleLevel(linSamp, uv - o2 + deltaUv, 0).rgb);
    return s * 0.2;
}

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 st = float2(1.0 / max(texW, 1.0), 1.0 / max(texH, 1.0));
    float zeroSad = patchSad(uv, float2(0.0, 0.0), st);
    if (zeroSad < 0.012) {
        return float4(0.0, 0.0, 1.0, 0.0);
    }

    float2 bestDelta = float2(0.0, 0.0);
    float bestSad = zeroSad;

    static const float2 kCoarse[18] = {
        float2(0, -28), float2(0, -18), float2(0, -10), float2(0, -4),
        float2(0,   4), float2(0,  10), float2(0,  18), float2(0, 28),
        float2(-16, 0), float2(-8,  0), float2(8,   0), float2(16, 0),
        float2(-10, -10), float2(10, -10), float2(-10, 10), float2(10, 10),
        float2(-6, -20), float2(6, 20)
    };
    [unroll]
    for (int i = 0; i < 18; ++i) {
        float2 dv = kCoarse[i] * st;
        float s = patchSad(uv, dv, st);
        if (s < bestSad) {
            bestSad = s;
            bestDelta = dv;
        }
    }

    static const float2 kFine[8] = {
        float2(-2, 0), float2(2, 0), float2(0, -2), float2(0, 2),
        float2(-1, -1), float2(1, -1), float2(-1, 1), float2(1, 1)
    };
    float2 baseDelta = bestDelta;
    [unroll]
    for (int j = 0; j < 8; ++j) {
        float2 dv = baseDelta + kFine[j] * st;
        float s = patchSad(uv, dv, st);
        if (s < bestSad) {
            bestSad = s;
            bestDelta = dv;
        }
    }

    float conf = saturate(1.0 - (bestSad / max(zeroSad, 0.001)));
    if (conf < 0.08) {
        return float4(0.0, 0.0, 0.0, 0.25);
    }
    return float4(bestDelta.x, bestDelta.y, conf, 1.0);
}
)";

const char* kPresentPsSrc = R"(
cbuffer Params : register(b0) {
    float widgetW, widgetH, phoneX, phoneY;
    float phoneW, phoneH, texW, texH;
    float radiusPx, borderPx, alphaT, flipY;
    float borderless, frameGenOn, pad0, pad1;
    float4 bgColor;
    float4 bezelColor;
};
Texture2D<float4> texPrev : register(t0);
Texture2D<float4> texCurr : register(t1);
Texture2D<float4> texFlow : register(t2);
SamplerState linSamp : register(s0);

static float sdRoundBox(float2 p, float2 b, float r) {
    float2 q = abs(p) - b + float2(r, r);
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r;
}

float4 main(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
    float2 px = float2(uv.x * widgetW, uv.y * widgetH);
    float2 pCenter = float2(phoneX + phoneW * 0.5, phoneY + phoneH * 0.5);
    float2 pHalf = float2(phoneW * 0.5, phoneH * 0.5);
    float2 rel = px - pCenter;

    float innerDist = sdRoundBox(rel, pHalf, radiusPx);
    float outerPad = borderPx;
    float outerDist = sdRoundBox(rel, pHalf + float2(outerPad, outerPad), radiusPx + outerPad * 0.65);

    if (outerDist > 0.75) {
        return bgColor;
    }

    float2 puv = (px - float2(phoneX, phoneY)) / max(float2(phoneW, phoneH), float2(1.0, 1.0));
    float2 suv = float2(puv.x, (flipY > 0.5) ? (1.0 - puv.y) : puv.y);
    suv = saturate(suv);

    float3 screenRgb;
    if (frameGenOn < 0.5 || alphaT >= 0.999) {
        screenRgb = texCurr.Sample(linSamp, suv).rgb;
    } else {
        float2 fStep = float2(4.0 / max(texW, 1.0), 4.0 / max(texH, 1.0));
        float4 fC = texFlow.Sample(linSamp, suv);
        float4 fN = texFlow.Sample(linSamp, suv + float2(0, -fStep.y));
        float4 fS = texFlow.Sample(linSamp, suv + float2(0,  fStep.y));
        float4 fW = texFlow.Sample(linSamp, suv + float2(-fStep.x, 0));
        float4 fE = texFlow.Sample(linSamp, suv + float2( fStep.x, 0));
        float4 flow = (fC * 2.0 + fN + fS + fW + fE) * (1.0 / 6.0);

        if (flow.w < 0.1) {
            screenRgb = texCurr.Sample(linSamp, suv).rgb;
        } else {
            float2 uv0 = saturate(suv - flow.xy * alphaT);
            float2 uv1 = saturate(suv + flow.xy * (1.0 - alphaT));
            float3 c0 = texPrev.Sample(linSamp, uv0).rgb;
            float3 c1 = texCurr.Sample(linSamp, uv1).rgb;
            float diff = dot(abs(c0 - c1), float3(0.299, 0.587, 0.114));
            float matchW = saturate(1.0 - diff * 3.5) * saturate(flow.z);
            float3 interp = lerp(c0, c1, alphaT);
            float3 direct = lerp(texPrev.Sample(linSamp, suv).rgb,
                                 texCurr.Sample(linSamp, suv).rgb, alphaT);
            float3 fallbackRgb = lerp(c1, direct, 0.25);
            screenRgb = lerp(fallbackRgb, interp, matchW);
        }
    }

    float innerMask = saturate(0.5 - innerDist);
    float outerMask = saturate(0.5 - outerDist);
    float4 innerCol = float4(screenRgb, 1.0);

    float4 bodyCol = bezelColor;
    if (borderless > 0.5 && outerDist > -2.0) {
        bodyCol = float4(0.36, 0.42, 0.52, 1.0);
    }

    float4 combined = lerp(bodyCol, innerCol, innerMask);
    return lerp(bgColor, combined, outerMask);
}
)";

#endif // _WIN32

} // namespace

class DisplayD3D11RhiCanvas
#ifdef _WIN32
    : public QRhiWidget
#else
    : public QWidget
#endif
{
public:
    explicit DisplayD3D11RhiCanvas(DisplayViewport* owner)
#ifdef _WIN32
        : QRhiWidget(owner), m_owner(owner) {
        setApi(QRhiWidget::Api::Direct3D11);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setAttribute(Qt::WA_NoSystemBackground, true);
        setAttribute(Qt::WA_AlwaysStackOnTop, false);
    }
#else
        : QWidget(owner), m_owner(owner) {}
#endif

    ~DisplayD3D11RhiCanvas() override {
#ifdef _WIN32
        releaseD3DResources();
#endif
    }

    bool isZeroCopyActive() const { return m_zeroCopyOpened; }
    bool isRhiReady() const { return m_rhiInitialized; }

    void setSharedD3DFrame(const qemu_backend::SharedD3DFrameInfo& info) {
#ifdef _WIN32
        m_pendingInfo = info;
        m_hasPendingInfo = true;
        m_usingCpuMode = false;
        m_needFlowUpdate = true;
        update();
#else
        Q_UNUSED(info);
#endif
    }

    void pushCpuFrame(const QImage& rgbaImg) {
#ifdef _WIN32
        if (rgbaImg.isNull()) return;
        m_pendingCpuImg = rgbaImg.copy();
        m_hasPendingCpuImg = true;
        m_usingCpuMode = true;
        m_needFlowUpdate = true;
        update();
#else
        Q_UNUSED(rgbaImg);
#endif
    }

    void clearSharedState() {
#ifdef _WIN32
        m_hasPendingInfo = false;
        m_hasOpenedHandles = false;
        m_hasValidPrevCurr = false;
        m_hasPendingCpuImg = false;
        m_usingCpuMode = true;
        m_lastSeq = 0;
        m_generation = 0;
        m_texW = 0;
        m_texH = 0;
        if (m_zeroCopyOpened) {
            m_zeroCopyOpened = false;
            if (m_owner) {
                emit m_owner->zeroCopyStatusChanged(false);
            }
        }
        releaseSharedTextures();
        update();
#endif
    }

    QImage grabCurrentTextureSnapshot() {
#ifdef _WIN32
        ID3D11Texture2D* srcTex = activeCurrTexture();
        if (!m_dev || !m_ctx || !srcTex || m_texW == 0 || m_texH == 0) {
            return {};
        }
        D3D11_TEXTURE2D_DESC sd{};
        srcTex->GetDesc(&sd);
        sd.BindFlags = 0;
        sd.MiscFlags = 0;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* staging = nullptr;
        if (FAILED(m_dev->CreateTexture2D(&sd, nullptr, &staging)) || !staging) {
            return {};
        }
        m_ctx->CopyResource(staging, srcTex);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        QImage out;
        if (SUCCEEDED(m_ctx->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)) && mapped.pData) {
            const int w = static_cast<int>(sd.Width);
            const int h = static_cast<int>(sd.Height);
            const bool isBgra = (sd.Format == DXGI_FORMAT_B8G8R8A8_UNORM ||
                                 sd.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB);
            out = QImage(w, h, QImage::Format_RGBA8888);
            const auto* srcBytes = static_cast<const uint8_t*>(mapped.pData);
            for (int y = 0; y < h; ++y) {
                const uint8_t* sRow = srcBytes + static_cast<size_t>(y) * mapped.RowPitch;
                uint8_t* dRow = out.scanLine(y);
                if (isBgra) {
                    for (int x = 0; x < w; ++x) {
                        dRow[x * 4 + 0] = sRow[x * 4 + 2];
                        dRow[x * 4 + 1] = sRow[x * 4 + 1];
                        dRow[x * 4 + 2] = sRow[x * 4 + 0];
                        dRow[x * 4 + 3] = 0xFF;
                    }
                } else {
                    std::memcpy(dRow, sRow, static_cast<size_t>(w) * 4);
                    for (int x = 0; x < w; ++x) {
                        dRow[x * 4 + 3] = 0xFF;
                    }
                }
            }
            m_ctx->Unmap(staging, 0);
        }
        staging->Release();
        return out;
#else
        return {};
#endif
    }

protected:
#ifdef _WIN32
    void initialize(QRhiCommandBuffer* cb) override {
        Q_UNUSED(cb);
        QRhi* r = rhi();
        if (!r || r->backend() != QRhi::D3D11) {
            m_rhiInitialized = false;
            return;
        }
        const auto* nh = static_cast<const QRhiD3D11NativeHandles*>(r->nativeHandles());
        if (!nh || !nh->dev || !nh->context) {
            m_rhiInitialized = false;
            return;
        }
        auto* newDev = static_cast<ID3D11Device*>(nh->dev);
        auto* newCtx = static_cast<ID3D11DeviceContext*>(nh->context);
        if (m_dev == newDev && m_ctx == newCtx && m_pipelinesReady) {
            m_rhiInitialized = true;
            return;
        }

        releaseD3DResources();
        m_dev = newDev;
        m_ctx = newCtx;
        m_dev->AddRef();
        m_ctx->AddRef();
        m_luidLow = nh->adapterLuidLow;
        m_luidHigh = nh->adapterLuidHigh;

        if (m_luidLow == 0 && m_luidHigh == 0) {
            IDXGIDevice* dxgiDev = nullptr;
            if (SUCCEEDED(m_dev->QueryInterface(__uuidof(IDXGIDevice),
                                                reinterpret_cast<void**>(&dxgiDev))) &&
                dxgiDev) {
                IDXGIAdapter* ad = nullptr;
                if (SUCCEEDED(dxgiDev->GetAdapter(&ad)) && ad) {
                    DXGI_ADAPTER_DESC desc{};
                    if (SUCCEEDED(ad->GetDesc(&desc))) {
                        m_luidLow = static_cast<uint32_t>(desc.AdapterLuid.LowPart);
                        m_luidHigh = static_cast<int32_t>(desc.AdapterLuid.HighPart);
                    }
                    ad->Release();
                }
                dxgiDev->Release();
            }
        }

        m_pipelinesReady = compileShadersAndStates();
        m_rhiInitialized = m_pipelinesReady;
        LOG_LAUNCHER_INFO("DisplayD3D11RhiCanvas: Initialized D3D11 RHI (LUID=0x{:x}:{:08x}, shadersReady={})",
                          m_luidHigh, m_luidLow, m_pipelinesReady);
    }

    void render(QRhiCommandBuffer* cb) override {
        if (!cb || !m_rhiInitialized || !m_pipelinesReady || !colorTexture()) {
            return;
        }

        if (!m_usingCpuMode && m_hasPendingInfo) {
            processPendingSharedD3D();
        } else if (m_usingCpuMode && m_hasPendingCpuImg) {
            processPendingCpuImage();
        }

        ID3D11Texture2D* targetTex = reinterpret_cast<ID3D11Texture2D*>(
            static_cast<uintptr_t>(colorTexture()->nativeTexture().object));
        if (!targetTex) {
            return;
        }
        ensureOutputRtv(targetTex);
        if (!m_outputRtv) {
            return;
        }

        ID3D11ShaderResourceView* prevSrv = activePrevSrv();
        ID3D11ShaderResourceView* currSrv = activeCurrSrv();

        const bool hasValidTex = (prevSrv != nullptr && currSrv != nullptr && m_texW > 0 && m_texH > 0);
        const auto fgMode = m_owner ? m_owner->frameGenMode() : DisplayViewport::FrameGenMode::Off;
        const float alpha = m_owner ? static_cast<float>(m_owner->m_currentAlpha) : 1.0f;
        const bool fgActive = hasValidTex && m_hasValidPrevCurr &&
                              fgMode != DisplayViewport::FrameGenMode::Off &&
                              alpha > 0.001f && alpha < 0.999f;

        QSizeF widgetSz(width(), height());
        if (colorTexture()->pixelSize().width() > 0 && colorTexture()->pixelSize().height() > 0) {
            widgetSz = QSizeF(colorTexture()->pixelSize());
        }
        const qreal dpr = (width() > 0) ? (widgetSz.width() / static_cast<qreal>(width())) : 1.0;

        QRectF phoneRect;
        bool borderless = false;
        if (m_owner) {
            QMutexLocker locker(&m_owner->m_frameMutex);
            borderless = m_owner->m_borderlessMode;
            phoneRect = m_owner->phoneRectLocked(QSize(width(), height()));
        } else {
            phoneRect = QRectF(0, 0, width(), height());
        }

        FrameGenConstants cbData{};
        cbData.widgetW = static_cast<float>(widgetSz.width());
        cbData.widgetH = static_cast<float>(widgetSz.height());
        cbData.phoneX = static_cast<float>(phoneRect.x() * dpr);
        cbData.phoneY = static_cast<float>(phoneRect.y() * dpr);
        cbData.phoneW = static_cast<float>(phoneRect.width() * dpr);
        cbData.phoneH = static_cast<float>(phoneRect.height() * dpr);
        cbData.texW = static_cast<float>(std::max(1u, m_texW));
        cbData.texH = static_cast<float>(std::max(1u, m_texH));
        cbData.radiusPx = static_cast<float>(19.0 * dpr);
        cbData.borderPx = static_cast<float>((borderless ? 10.0 : 3.5) * dpr);
        cbData.alphaT = alpha;
        cbData.flipY = 0.0f;
        cbData.borderless = borderless ? 1.0f : 0.0f;
        cbData.frameGenOn = (hasValidTex && fgActive) ? 1.0f : 0.0f;
        if (borderless) {
            cbData.bgColor[0] = 0.0f; cbData.bgColor[1] = 0.0f;
            cbData.bgColor[2] = 0.0f; cbData.bgColor[3] = 0.0f;
            cbData.bezelColor[0] = 32.0f / 255.0f; cbData.bezelColor[1] = 36.0f / 255.0f;
            cbData.bezelColor[2] = 46.0f / 255.0f; cbData.bezelColor[3] = 1.0f;
        } else {
            cbData.bgColor[0] = 30.0f / 255.0f; cbData.bgColor[1] = 30.0f / 255.0f;
            cbData.bgColor[2] = 30.0f / 255.0f; cbData.bgColor[3] = 1.0f;
            cbData.bezelColor[0] = 109.0f / 255.0f; cbData.bezelColor[1] = 127.0f / 255.0f;
            cbData.bezelColor[2] = 154.0f / 255.0f; cbData.bezelColor[3] = 1.0f;
        }

        cb->beginPass(renderTarget(), QColor(0, 0, 0, 0), {1.0f, 0}, nullptr,
                      QRhiCommandBuffer::ExternalContent);
        cb->beginExternal();

        m_ctx->IASetInputLayout(nullptr);
        m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        m_ctx->RSSetState(m_rastState);
        float blendFactor[4] = {0, 0, 0, 0};
        m_ctx->OMSetBlendState(m_blendState, blendFactor, 0xFFFFFFFF);
        m_ctx->VSSetShader(m_vs, nullptr, 0);
        m_ctx->PSSetSamplers(0, 1, &m_linearSampler);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(m_ctx->Map(m_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            std::memcpy(mapped.pData, &cbData, sizeof(cbData));
            m_ctx->Unmap(m_cb, 0);
        }
        m_ctx->PSSetConstantBuffers(0, 1, &m_cb);

        if (fgActive && m_needFlowUpdate) {
            ensureFlowBuffer(m_texW, m_texH);
            if (m_flowRtv && m_flowSrv) {
                D3D11_VIEWPORT fvp{0.0f, 0.0f,
                                   static_cast<float>(m_flowW),
                                   static_cast<float>(m_flowH), 0.0f, 1.0f};
                m_ctx->OMSetRenderTargets(1, &m_flowRtv, nullptr);
                m_ctx->RSSetViewports(1, &fvp);
                m_ctx->PSSetShader(m_flowPs, nullptr, 0);
                ID3D11ShaderResourceView* srvs[2] = {prevSrv, currSrv};
                m_ctx->PSSetShaderResources(0, 2, srvs);
                m_ctx->Draw(3, 0);
                ID3D11ShaderResourceView* nullSrvs[2] = {nullptr, nullptr};
                m_ctx->PSSetShaderResources(0, 2, nullSrvs);
                m_needFlowUpdate = false;
            }
        }

        if (hasValidTex) {
            D3D11_VIEWPORT pvp{0.0f, 0.0f, cbData.widgetW, cbData.widgetH, 0.0f, 1.0f};
            m_ctx->OMSetRenderTargets(1, &m_outputRtv, nullptr);
            m_ctx->RSSetViewports(1, &pvp);
            m_ctx->PSSetShader(m_presentPs, nullptr, 0);
            ID3D11ShaderResourceView* psrvs[3] = {prevSrv, currSrv, m_flowSrv};
            m_ctx->PSSetShaderResources(0, 3, psrvs);
            m_ctx->Draw(3, 0);
            ID3D11ShaderResourceView* nullSrvs[3] = {nullptr, nullptr, nullptr};
            m_ctx->PSSetShaderResources(0, 3, nullSrvs);
        } else {
            const float clearCol[4] = {
                cbData.bgColor[0], cbData.bgColor[1], cbData.bgColor[2], cbData.bgColor[3]
            };
            m_ctx->ClearRenderTargetView(m_outputRtv, clearCol);
        }

        m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        cb->endExternal();
        cb->endPass();

        if (hasValidTex && m_owner) {
            m_owner->onOutputFramePresented();
        }
    }

    void releaseResources() override {
        releaseD3DResources();
        m_rhiInitialized = false;
    }
#endif

private:
#ifdef _WIN32
    void releaseSharedTextures() {
        for (int i = 0; i < 2; ++i) {
            safeRelease(m_sharedSrv[i]);
            safeRelease(m_sharedTex[i]);
        }
        m_hasOpenedHandles = false;
    }

    void releaseCpuTextures() {
        for (int i = 0; i < 2; ++i) {
            safeRelease(m_cpuSrv[i]);
            safeRelease(m_cpuTex[i]);
        }
        m_cpuTexW = 0;
        m_cpuTexH = 0;
    }

    void releaseFlowBuffer() {
        safeRelease(m_flowRtv);
        safeRelease(m_flowSrv);
        safeRelease(m_flowTex);
        m_flowW = 0;
        m_flowH = 0;
    }

    void releaseD3DResources() {
        safeRelease(m_outputRtv);
        m_outputTexRaw = nullptr;
        releaseFlowBuffer();
        releaseSharedTextures();
        releaseCpuTextures();
        safeRelease(m_vs);
        safeRelease(m_flowPs);
        safeRelease(m_presentPs);
        safeRelease(m_linearSampler);
        safeRelease(m_cb);
        safeRelease(m_rastState);
        safeRelease(m_blendState);
        safeRelease(m_ctx);
        safeRelease(m_dev);
        m_pipelinesReady = false;
    }

    bool compileShadersAndStates() {
        PfnD3DCompile d3dCompile = loadD3DCompile();
        if (!d3dCompile) {
            LOG_LAUNCHER_WARN("DisplayD3D11RhiCanvas: d3dcompiler_47.dll unavailable; using software viewport.");
            return false;
        }
        auto compile = [&](const char* src, const char* target, ID3DBlob** out) -> bool {
            ID3DBlob* err = nullptr;
            HRESULT hr = d3dCompile(src, std::strlen(src), nullptr, nullptr, nullptr,
                                    "main", target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                                    out, &err);
            if (FAILED(hr) || !*out) {
                if (err) {
                    LOG_LAUNCHER_ERROR("DisplayD3D11RhiCanvas: HLSL compile ({}) failed: {}",
                                       target,
                                       std::string(static_cast<const char*>(err->GetBufferPointer()),
                                                   err->GetBufferSize()));
                    err->Release();
                }
                return false;
            }
            if (err) err->Release();
            return true;
        };

        ID3DBlob *vsBlob = nullptr, *flowBlob = nullptr, *presBlob = nullptr;
        if (!compile(kFullscreenVsSrc, "vs_5_0", &vsBlob) ||
            !compile(kMotionFlowPsSrc, "ps_5_0", &flowBlob) ||
            !compile(kPresentPsSrc, "ps_5_0", &presBlob)) {
            safeRelease(vsBlob);
            safeRelease(flowBlob);
            safeRelease(presBlob);
            return false;
        }

        HRESULT hr = m_dev->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &m_vs);
        if (SUCCEEDED(hr)) {
            hr = m_dev->CreatePixelShader(flowBlob->GetBufferPointer(), flowBlob->GetBufferSize(), nullptr, &m_flowPs);
        }
        if (SUCCEEDED(hr)) {
            hr = m_dev->CreatePixelShader(presBlob->GetBufferPointer(), presBlob->GetBufferSize(), nullptr, &m_presentPs);
        }
        vsBlob->Release();
        flowBlob->Release();
        presBlob->Release();
        if (FAILED(hr)) {
            return false;
        }

        D3D11_SAMPLER_DESC sdesc{};
        sdesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sdesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sdesc.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(m_dev->CreateSamplerState(&sdesc, &m_linearSampler))) return false;

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(FrameGenConstants);
        cbd.Usage = D3D11_USAGE_DYNAMIC;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_dev->CreateBuffer(&cbd, nullptr, &m_cb))) return false;

        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        if (FAILED(m_dev->CreateRasterizerState(&rd, &m_rastState))) return false;

        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].BlendEnable = FALSE;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(m_dev->CreateBlendState(&bd, &m_blendState))) return false;

        return true;
    }

    void ensureOutputRtv(ID3D11Texture2D* tex) {
        if (tex == m_outputTexRaw && m_outputRtv) {
            return;
        }
        safeRelease(m_outputRtv);
        m_outputTexRaw = tex;
        if (tex) {
            m_dev->CreateRenderTargetView(tex, nullptr, &m_outputRtv);
        }
    }

    void ensureFlowBuffer(uint32_t w, uint32_t h) {
        const uint32_t fw = std::max(16u, (w + 3u) / 4u);
        const uint32_t fh = std::max(16u, (h + 3u) / 4u);
        if (m_flowTex && m_flowW == fw && m_flowH == fh) {
            return;
        }
        releaseFlowBuffer();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = fw;
        td.Height = fh;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_flowTex)) || !m_flowTex) {
            return;
        }
        m_dev->CreateRenderTargetView(m_flowTex, nullptr, &m_flowRtv);
        m_dev->CreateShaderResourceView(m_flowTex, nullptr, &m_flowSrv);
        m_flowW = fw;
        m_flowH = fh;
    }

    void processPendingSharedD3D() {
        m_hasPendingInfo = false;
        const auto& info = m_pendingInfo;

        const bool luidMatches = (info.adapterLuidLow == m_luidLow &&
                                  info.adapterLuidHigh == m_luidHigh);
        if (!luidMatches || info.handle0 == 0 || info.handle1 == 0) {
            if (m_zeroCopyOpened) {
                m_zeroCopyOpened = false;
                if (m_owner) emit m_owner->zeroCopyStatusChanged(false);
            }
            return;
        }

        if (!m_hasOpenedHandles || info.generation != m_generation ||
            info.width != m_texW || info.height != m_texH) {
            releaseSharedTextures();
            HANDLE h0 = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(info.handle0));
            HANDLE h1 = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(info.handle1));
            HRESULT hr0 = m_dev->OpenSharedResource(h0, __uuidof(ID3D11Texture2D),
                                                    reinterpret_cast<void**>(&m_sharedTex[0]));
            HRESULT hr1 = m_dev->OpenSharedResource(h1, __uuidof(ID3D11Texture2D),
                                                    reinterpret_cast<void**>(&m_sharedTex[1]));
            if (FAILED(hr0) || FAILED(hr1) || !m_sharedTex[0] || !m_sharedTex[1]) {
                LOG_LAUNCHER_WARN("DisplayD3D11RhiCanvas: OpenSharedResource failed (0x{:08x}, 0x{:08x})",
                                  static_cast<unsigned long>(hr0), static_cast<unsigned long>(hr1));
                releaseSharedTextures();
                if (m_zeroCopyOpened) {
                    m_zeroCopyOpened = false;
                    if (m_owner) emit m_owner->zeroCopyStatusChanged(false);
                }
                return;
            }
            for (int i = 0; i < 2; ++i) {
                if (FAILED(m_dev->CreateShaderResourceView(m_sharedTex[i], nullptr, &m_sharedSrv[i]))) {
                    releaseSharedTextures();
                    return;
                }
            }
            m_texW = info.width;
            m_texH = info.height;
            m_generation = info.generation;
            m_hasOpenedHandles = true;
            m_currIdx = info.frontIndex & 1u;
            m_prevIdx = m_currIdx;
            m_hasValidPrevCurr = false;
            m_lastSeq = info.seq;
            if (!m_zeroCopyOpened) {
                m_zeroCopyOpened = true;
                if (m_owner) emit m_owner->zeroCopyStatusChanged(true);
            }
            return;
        }

        const uint32_t nextIdx = info.frontIndex & 1u;
        if (info.seq != m_lastSeq) {
            const uint32_t delta = info.seq - m_lastSeq;
            if (delta == 1 && nextIdx != m_currIdx) {
                m_prevIdx = m_currIdx;
                m_currIdx = nextIdx;
                m_hasValidPrevCurr = true;
            } else {
                m_prevIdx = nextIdx;
                m_currIdx = nextIdx;
                m_hasValidPrevCurr = false;
            }
            m_lastSeq = info.seq;
        }
    }

    void processPendingCpuImage() {
        m_hasPendingCpuImg = false;
        if (m_pendingCpuImg.isNull()) return;
        const uint32_t w = static_cast<uint32_t>(m_pendingCpuImg.width());
        const uint32_t h = static_cast<uint32_t>(m_pendingCpuImg.height());
        if (w == 0 || h == 0) return;

        if (!m_cpuTex[0] || !m_cpuTex[1] || m_cpuTexW != w || m_cpuTexH != h) {
            releaseCpuTextures();
            D3D11_TEXTURE2D_DESC td{};
            td.Width = w;
            td.Height = h;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            for (int i = 0; i < 2; ++i) {
                if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_cpuTex[i])) || !m_cpuTex[i] ||
                    FAILED(m_dev->CreateShaderResourceView(m_cpuTex[i], nullptr, &m_cpuSrv[i]))) {
                    releaseCpuTextures();
                    return;
                }
            }
            m_cpuTexW = w;
            m_cpuTexH = h;
            m_texW = w;
            m_texH = h;
            m_cpuCurrIdx = 0;
            m_cpuPrevIdx = 0;
            m_hasValidPrevCurr = false;
        } else {
            m_cpuPrevIdx = m_cpuCurrIdx;
            m_cpuCurrIdx ^= 1u;
            m_hasValidPrevCurr = true;
        }

        const uint32_t dstIdx = m_cpuCurrIdx;
        m_ctx->UpdateSubresource(m_cpuTex[dstIdx], 0, nullptr,
                                 m_pendingCpuImg.constBits(),
                                 static_cast<UINT>(m_pendingCpuImg.bytesPerLine()), 0);
        m_texW = w;
        m_texH = h;
    }

    ID3D11Texture2D* activeCurrTexture() const {
        if (!m_usingCpuMode && m_hasOpenedHandles) {
            return m_sharedTex[m_currIdx & 1u];
        }
        return m_cpuTex[m_cpuCurrIdx & 1u];
    }

    ID3D11ShaderResourceView* activeCurrSrv() const {
        if (!m_usingCpuMode && m_hasOpenedHandles) {
            return m_sharedSrv[m_currIdx & 1u];
        }
        return m_cpuSrv[m_cpuCurrIdx & 1u];
    }

    ID3D11ShaderResourceView* activePrevSrv() const {
        if (!m_usingCpuMode && m_hasOpenedHandles) {
            return m_sharedSrv[m_prevIdx & 1u];
        }
        return m_cpuSrv[m_cpuPrevIdx & 1u];
    }

    ID3D11Device* m_dev = nullptr;
    ID3D11DeviceContext* m_ctx = nullptr;
    uint32_t m_luidLow = 0;
    int32_t m_luidHigh = 0;

    ID3D11VertexShader* m_vs = nullptr;
    ID3D11PixelShader* m_flowPs = nullptr;
    ID3D11PixelShader* m_presentPs = nullptr;
    ID3D11SamplerState* m_linearSampler = nullptr;
    ID3D11Buffer* m_cb = nullptr;
    ID3D11RasterizerState* m_rastState = nullptr;
    ID3D11BlendState* m_blendState = nullptr;

    ID3D11Texture2D* m_outputTexRaw = nullptr;
    ID3D11RenderTargetView* m_outputRtv = nullptr;

    ID3D11Texture2D* m_flowTex = nullptr;
    ID3D11RenderTargetView* m_flowRtv = nullptr;
    ID3D11ShaderResourceView* m_flowSrv = nullptr;
    uint32_t m_flowW = 0;
    uint32_t m_flowH = 0;

    ID3D11Texture2D* m_sharedTex[2]{nullptr, nullptr};
    ID3D11ShaderResourceView* m_sharedSrv[2]{nullptr, nullptr};
    uint64_t m_generation = 0;
    uint32_t m_lastSeq = 0;
    uint32_t m_currIdx = 0;
    uint32_t m_prevIdx = 0;
    bool m_hasOpenedHandles = false;
    bool m_zeroCopyOpened = false;

    ID3D11Texture2D* m_cpuTex[2]{nullptr, nullptr};
    ID3D11ShaderResourceView* m_cpuSrv[2]{nullptr, nullptr};
    uint32_t m_cpuTexW = 0;
    uint32_t m_cpuTexH = 0;
    uint32_t m_cpuCurrIdx = 0;
    uint32_t m_cpuPrevIdx = 0;

    uint32_t m_texW = 0;
    uint32_t m_texH = 0;
    bool m_hasPendingInfo = false;
    qemu_backend::SharedD3DFrameInfo m_pendingInfo;
    bool m_hasPendingCpuImg = false;
    QImage m_pendingCpuImg;
    bool m_usingCpuMode = true;
    bool m_hasValidPrevCurr = false;
    bool m_needFlowUpdate = false;
    bool m_pipelinesReady = false;
    bool m_rhiInitialized = false;
#endif
    DisplayViewport* m_owner = nullptr;
};

DisplayViewport::DisplayViewport(QWidget* parent)
    : QWidget(parent) {
    setMinimumSize(270, 480);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setStyleSheet("background: transparent; border: 0;");
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    m_fpsClock.start();
    m_guestIntervalClock.start();
    m_lastTelemetryClock.start();
    m_subframeClock.start();

    m_scrollTimer = new QTimer(this);
    m_scrollTimer->setInterval(16);
    connect(m_scrollTimer, &QTimer::timeout, this, &DisplayViewport::onWheelScrollTick);

    m_frameGenTimer = new QTimer(this);
    connect(m_frameGenTimer, &QTimer::timeout, this, &DisplayViewport::onFrameGenTick);

    ensureRhiCanvasIfNeeded();
}

void DisplayViewport::ensureRhiCanvasIfNeeded() {
#ifdef _WIN32
    if (m_rhiCanvas) return;
    const bool disabledByEnv =
        qEnvironmentVariable("CUSTOM_ANDROID_FORCE_SW_VIEWPORT") == QStringLiteral("1");
    if (disabledByEnv || QGuiApplication::platformName() == QStringLiteral("offscreen")) {
        return;
    }
    m_rhiCanvas = new DisplayD3D11RhiCanvas(this);
    m_rhiCanvas->setGeometry(rect());
    updateRhiCanvasVisibility();
#endif
}

void DisplayViewport::updateRhiCanvasVisibility() {
    if (!m_rhiCanvas) return;
    bool showCanvas = false;
    {
        QMutexLocker locker(&m_frameMutex);
        showCanvas = m_hasSharedD3dFrame || !m_currentFrame.isNull();
    }
    m_rhiCanvas->setVisible(showCanvas);
}

bool DisplayViewport::usingRhiCanvas() const {
    return m_rhiCanvas != nullptr && m_rhiCanvas->isVisible() && m_rhiCanvas->isRhiReady();
}

bool DisplayViewport::isHardwareAccelerated() const {
    return m_rhiCanvas != nullptr && m_rhiCanvas->isRhiReady();
}

bool DisplayViewport::isD3D11ZeroCopyActive() const {
    return m_rhiCanvas != nullptr && m_rhiCanvas->isZeroCopyActive();
}

void DisplayViewport::updateFramebuffer(int width, int height, int stride, const uint8_t* pixels) {
    if (!pixels || width <= 0 || height <= 0) return;

    int totalFrames = 0;
    {
        QMutexLocker locker(&m_frameMutex);
        m_lastUpdateOnWidgetThread = QThread::currentThread() == thread();
        const bool resolutionChanged = m_fbWidth != width || m_fbHeight != height;
        m_fbWidth = width;
        m_fbHeight = height;
        m_hasSharedD3dFrame = false;
        if (m_currentFrame.width() != width || m_currentFrame.height() != height ||
            m_currentFrame.format() != QImage::Format_RGBA8888) {
            m_currentFrame = QImage(width, height, QImage::Format_RGBA8888);
        }
        const int copyBytes = std::min(stride, static_cast<int>(m_currentFrame.bytesPerLine()));
        for (int y = 0; y < height; ++y) {
            uint8_t* dst = m_currentFrame.scanLine(y);
            std::memcpy(dst, pixels + (y * stride), copyBytes);
            uint32_t* d32 = reinterpret_cast<uint32_t*>(dst);
            for (int x = 0; x < width; ++x) {
                d32[x] |= 0xFF000000U;
            }
        }
        m_frameCount++;
        totalFrames = m_frameCount;

        if (resolutionChanged || m_frameCount % 60 == 0 || m_frameCount == 1) {
            LOG_LAUNCHER_INFO("DisplayViewport: Frame #{} rendered [{}x{} RGBA_8888]", m_frameCount, width, height);
        }
    }

    onGuestFrameArrived(false);
    if (m_rhiCanvas) {
        updateRhiCanvasVisibility();
        m_rhiCanvas->pushCpuFrame(m_currentFrame);
    }
    emitTelemetryIfDue(totalFrames, true);

    if (!m_renderPaused) {
        scheduleRepaint();
    }
}

void DisplayViewport::updateFramebufferBytes(int width, int height, int stride, const QByteArray& pixels) {
    if (pixels.isEmpty() || width <= 0 || height <= 0) return;
    updateFramebuffer(width, height, stride, reinterpret_cast<const uint8_t*>(pixels.constData()));
}

void DisplayViewport::updateSharedD3DFrame(const qemu_backend::SharedD3DFrameInfo& info) {
    if (info.width == 0 || info.height == 0 || info.handle0 == 0 || info.handle1 == 0) {
        return;
    }

    ensureRhiCanvasIfNeeded();
    int totalFrames = 0;
    {
        QMutexLocker locker(&m_frameMutex);
        m_lastUpdateOnWidgetThread = QThread::currentThread() == thread();
        m_fbWidth = static_cast<int>(info.width);
        m_fbHeight = static_cast<int>(info.height);
        m_hasSharedD3dFrame = true;
        m_frameCount++;
        totalFrames = m_frameCount;
    }

    onGuestFrameArrived(true);
    if (m_rhiCanvas) {
        updateRhiCanvasVisibility();
        m_rhiCanvas->setSharedD3DFrame(info);
    }
    emitTelemetryIfDue(totalFrames, false);
}

void DisplayViewport::clearSharedD3DState() {
    {
        QMutexLocker locker(&m_frameMutex);
        m_hasSharedD3dFrame = false;
        m_zeroCopyActive = false;
    }
    if (m_frameGenTimer) {
        m_frameGenTimer->stop();
    }
    if (m_rhiCanvas) {
        m_rhiCanvas->clearSharedState();
        updateRhiCanvasVisibility();
    }
    emit zeroCopyStatusChanged(false);
}

void DisplayViewport::setFrameGenMode(FrameGenMode mode) {
    if (m_frameGenMode == mode) return;
    m_frameGenMode = mode;
    if (mode == FrameGenMode::Off) {
        m_currentAlpha = 1.0;
        if (m_frameGenTimer) m_frameGenTimer->stop();
    } else {
        m_subframeCount = (mode == FrameGenMode::X3) ? 3 : 2;
    }
    emitTelemetryIfDue(displayedFrameCount(), true);
    scheduleRepaint();
}

void DisplayViewport::onGuestFrameArrived(bool zeroCopy) {
    const qint64 dtMs = m_guestIntervalClock.restart();
    if (dtMs > 4 && dtMs < 200) {
        m_guestIntervalEwmaMs = m_guestIntervalEwmaMs * 0.75 + static_cast<double>(dtMs) * 0.25;
        m_guestIntervalEwmaMs = std::clamp(m_guestIntervalEwmaMs, 8.0, 67.0);
    }
    m_zeroCopyActive = zeroCopy && isD3D11ZeroCopyActive();
    m_guestWindowFrames++;
    m_subframeClock.restart();
    m_subframeIndex = 0;

    if (m_frameGenMode != FrameGenMode::Off && !m_renderPaused && m_rhiCanvas && m_rhiCanvas->isRhiReady()) {
        m_subframeCount = (m_frameGenMode == FrameGenMode::X3) ? 3 : 2;
        m_currentAlpha = 1.0 / static_cast<double>(m_subframeCount);
        updateFrameGenPacing();
    } else {
        m_currentAlpha = 1.0;
        if (m_frameGenTimer) m_frameGenTimer->stop();
    }
}

void DisplayViewport::onOutputFramePresented() {
    m_outputFrameCount++;
    m_outputWindowFrames++;
    emitTelemetryIfDue(displayedFrameCount(), false);
}

void DisplayViewport::updateFrameGenPacing() {
    if (!m_frameGenTimer || m_frameGenMode == FrameGenMode::Off || m_renderPaused) {
        return;
    }
    const int subframes = (m_frameGenMode == FrameGenMode::X3) ? 3 : 2;
    const int tickMs = std::clamp(
        static_cast<int>(std::lround(m_guestIntervalEwmaMs / static_cast<double>(subframes))),
        4, 28);
    if (m_frameGenTimer->interval() != tickMs) {
        m_frameGenTimer->setInterval(tickMs);
    }
    if (!m_frameGenTimer->isActive()) {
        m_frameGenTimer->start();
    }
}

void DisplayViewport::onFrameGenTick() {
    if (m_renderPaused || m_frameGenMode == FrameGenMode::Off || !m_rhiCanvas) {
        if (m_frameGenTimer) m_frameGenTimer->stop();
        m_currentAlpha = 1.0;
        return;
    }

    // Snap cleanly back to the exact latest guest frame once guest activity idles > 150ms.
    if (m_subframeClock.elapsed() > 150) {
        m_frameGenTimer->stop();
        if (m_currentAlpha < 0.999) {
            m_currentAlpha = 1.0;
            m_rhiCanvas->update();
        }
        return;
    }

    const int totalSteps = (m_frameGenMode == FrameGenMode::X3) ? 3 : 2;
    if (m_subframeIndex + 1 < totalSteps) {
        m_subframeIndex++;
        m_currentAlpha = std::min(1.0, static_cast<double>(m_subframeIndex + 1) /
                                             static_cast<double>(totalSteps));
        m_rhiCanvas->update();
    } else {
        // Hold steady at alpha = 1.0 until the next guest frame arrives or 150ms idle closes timer.
        if (m_currentAlpha < 0.999) {
            m_currentAlpha = 1.0;
            m_rhiCanvas->update();
        }
    }
}

void DisplayViewport::emitTelemetryIfDue(int totalFrames, bool force) {
    const qint64 elapsedMs = m_fpsClock.elapsed();
    if (elapsedMs >= 500) {
        m_guestFps = (static_cast<double>(m_guestWindowFrames) * 1000.0) /
                     static_cast<double>(elapsedMs);
        m_outputFps = (static_cast<double>(m_outputWindowFrames) * 1000.0) /
                      static_cast<double>(elapsedMs);
        if (!m_rhiCanvas || !m_rhiCanvas->isVisible()) {
            m_outputFps = m_guestFps;
        }
        m_guestWindowFrames = 0;
        m_outputWindowFrames = 0;
        m_fpsClock.restart();
        force = true;
    } else if (!force && m_lastTelemetryClock.elapsed() < 250) {
        return;
    }
    if (force) {
        m_lastTelemetryClock.restart();
        const double outFps = (m_outputFps > 0.1 || m_frameGenMode != FrameGenMode::Off)
                                  ? std::max(m_outputFps, m_guestFps)
                                  : m_guestFps;
        emit fpsUpdated(outFps, totalFrames);
        emit telemetryUpdated(m_guestFps, outFps, static_cast<int>(m_frameGenMode),
                              isD3D11ZeroCopyActive(), totalFrames);
    }
}

void DisplayViewport::scheduleRepaint() {
    if (m_rhiCanvas && m_rhiCanvas->isVisible()) {
        m_rhiCanvas->update();
    } else {
        update();
    }
}

int DisplayViewport::displayedFrameCount() const {
    QMutexLocker locker(&m_frameMutex);
    return m_frameCount;
}

double DisplayViewport::currentFps() const {
    return (m_outputFps > 0.1) ? std::max(m_outputFps, m_guestFps) : m_guestFps;
}

double DisplayViewport::guestFps() const {
    return m_guestFps;
}

double DisplayViewport::outputFps() const {
    return currentFps();
}

QSize DisplayViewport::framebufferSize() const {
    QMutexLocker locker(&m_frameMutex);
    return QSize(m_fbWidth, m_fbHeight);
}

void DisplayViewport::setTargetResolution(const QSize& size) {
    if (size.width() <= 0 || size.height() <= 0) {
        return;
    }
    {
        QMutexLocker locker(&m_frameMutex);
        if (m_targetSize == size) {
            return;
        }
        m_targetSize = size;
    }
    scheduleRepaint();
}

QSize DisplayViewport::targetResolution() const {
    QMutexLocker locker(&m_frameMutex);
    return m_targetSize;
}

QSize DisplayViewport::effectivePhoneSizeLocked() const {
    const QSize base = (m_targetSize.width() > 0 && m_targetSize.height() > 0)
                           ? m_targetSize
                           : QSize(720, 1560);
    if ((!m_hasSharedD3dFrame && m_currentFrame.isNull()) || m_fbWidth <= 0 || m_fbHeight <= 0) {
        return base;
    }
    const double frameAspect = static_cast<double>(m_fbWidth) / static_cast<double>(m_fbHeight);
    const double baseAspect = static_cast<double>(base.width()) / static_cast<double>(base.height());
    const double rotAspect = static_cast<double>(base.height()) / static_cast<double>(base.width());
    if ((std::abs(frameAspect - baseAspect) / baseAspect) <= 0.12 ||
        (std::abs(frameAspect - rotAspect) / rotAspect) <= 0.12) {
        return QSize(m_fbWidth, m_fbHeight);
    }
    return base;
}

QSize DisplayViewport::effectivePhoneSize() const {
    QMutexLocker locker(&m_frameMutex);
    return effectivePhoneSizeLocked();
}

QImage DisplayViewport::currentFrameSnapshot() const {
    if (m_rhiCanvas && m_hasSharedD3dFrame) {
        QImage snap = m_rhiCanvas->grabCurrentTextureSnapshot();
        if (!snap.isNull()) {
            return snap;
        }
    }
    QMutexLocker locker(&m_frameMutex);
    return m_currentFrame.copy();
}

bool DisplayViewport::lastUpdateRanOnWidgetThread() const {
    QMutexLocker locker(&m_frameMutex);
    return m_lastUpdateOnWidgetThread;
}

QRectF DisplayViewport::phoneRectLocked(const QSize& widgetSize) const {
    const QSize phoneTarget = effectivePhoneSizeLocked();
    const QSize inset = m_borderlessMode ? QSize(24, 24) : QSize(10, 10);
    const QSize usable(std::max(1, widgetSize.width() - inset.width()),
                       std::max(1, widgetSize.height() - inset.height()));
    const QSize phoneSize = phoneTarget.scaled(usable, Qt::KeepAspectRatio);
    const qreal x = (widgetSize.width() - phoneSize.width()) / 2.0;
    const qreal y = (widgetSize.height() - phoneSize.height()) / 2.0;
    return QRectF(x, y, phoneSize.width(), phoneSize.height());
}

void DisplayViewport::setBorderlessMode(bool enabled) {
    if (m_borderlessMode == enabled) return;
    m_borderlessMode = enabled;
    m_draggingWindow = false;
    setCursor(Qt::ArrowCursor);
    setAttribute(Qt::WA_NoSystemBackground, enabled);
    scheduleRepaint();
}

void DisplayViewport::setRenderPaused(bool paused) {
    m_renderPaused = paused;
    if (paused && m_frameGenTimer) {
        m_frameGenTimer->stop();
        m_currentAlpha = 1.0;
    }
    if (!paused) {
        scheduleRepaint();
    }
}

bool DisplayViewport::saveScreenshot(const QString& filePath) const {
    const QImage snap = currentFrameSnapshot();
    if (snap.isNull() || filePath.trimmed().isEmpty()) {
        return false;
    }
    return snap.save(filePath);
}

QPoint DisplayViewport::mapToFramebuffer(const QPoint& pos) const {
    QMutexLocker locker(&m_frameMutex);
    if (m_fbWidth <= 0 || m_fbHeight <= 0) return QPoint(0, 0);

    const QSize widgetSize = size();
    const QRectF phoneRect = phoneRectLocked(widgetSize);
    const QSize phoneScaled(qRound(phoneRect.width()), qRound(phoneRect.height()));
    const QSize scaledSize = QSize(m_fbWidth, m_fbHeight).scaled(phoneScaled, Qt::KeepAspectRatio);

    const int offsetX = (widgetSize.width() - scaledSize.width()) / 2;
    const int offsetY = (widgetSize.height() - scaledSize.height()) / 2;

    const int relX = pos.x() - offsetX;
    const int relY = pos.y() - offsetY;

    if (scaledSize.width() <= 0 || scaledSize.height() <= 0) return QPoint(0, 0);

    int fbX = (relX * m_fbWidth) / scaledSize.width();
    int fbY = (relY * m_fbHeight) / scaledSize.height();

    fbX = std::clamp(fbX, 0, m_fbWidth - 1);
    fbY = std::clamp(fbY, 0, m_fbHeight - 1);

    return QPoint(fbX, fbY);
}

void DisplayViewport::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    if (m_rhiCanvas) {
        m_rhiCanvas->setGeometry(rect());
    }
}

void DisplayViewport::mousePressEvent(QMouseEvent* event) {
    setFocus();
    if (event->button() == Qt::LeftButton) {
        if (m_borderlessMode && window()) {
            bool startWindowDrag = (event->modifiers() & Qt::AltModifier) != 0;
            if (!startWindowDrag) {
                QMutexLocker locker(&m_frameMutex);
                startWindowDrag = !phoneRectLocked(size()).contains(event->pos());
            }
            if (startWindowDrag) {
                cancelWheelScroll();
                m_draggingWindow = true;
                m_windowDragOffset = event->globalPosition().toPoint() - window()->frameGeometry().topLeft();
                setCursor(Qt::SizeAllCursor);
                event->accept();
                return;
            }
        }
        cancelWheelScroll();
        m_leftMouseDown = true;
        QPoint p = mapToFramebuffer(event->pos());
        emit pointerEvent(p.x(), p.y(), 1);
    }
}

void DisplayViewport::mouseMoveEvent(QMouseEvent* event) {
    if (m_draggingWindow && window() && (event->buttons() & Qt::LeftButton)) {
        window()->move(event->globalPosition().toPoint() - m_windowDragOffset);
        event->accept();
        return;
    }
    if (m_borderlessMode && !(event->buttons() & Qt::LeftButton)) {
        bool overBezel = false;
        {
            QMutexLocker locker(&m_frameMutex);
            overBezel = !phoneRectLocked(size()).contains(event->pos());
        }
        setCursor(overBezel ? Qt::SizeAllCursor : Qt::ArrowCursor);
    }
    if (event->buttons() & Qt::LeftButton) {
        QPoint p = mapToFramebuffer(event->pos());
        emit pointerEvent(p.x(), p.y(), 1);
    }
}

void DisplayViewport::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() == Qt::LeftButton) {
        if (m_draggingWindow) {
            m_draggingWindow = false;
            event->accept();
            return;
        }
        m_leftMouseDown = false;
        QPoint p = mapToFramebuffer(event->pos());
        emit pointerEvent(p.x(), p.y(), 0);
    }
}

void DisplayViewport::wheelEvent(QWheelEvent* event) {
    if (m_leftMouseDown || m_fbWidth <= 0 || m_fbHeight <= 0) {
        event->ignore();
        return;
    }
    int fbDeltaY = 0;
    const QPoint pixelDelta = event->pixelDelta();
    const QPoint angleDelta = event->angleDelta();
    if (!pixelDelta.isNull() && pixelDelta.y() != 0) {
        fbDeltaY = pixelDelta.y() * 2;
    } else if (!angleDelta.isNull() && angleDelta.y() != 0) {
        const int pixelsPerNotch = std::max(40, (m_fbHeight * 16) / 100);
        fbDeltaY = (angleDelta.y() * pixelsPerNotch) / 120;
    }
    if (fbDeltaY == 0) {
        event->ignore();
        return;
    }

    const int minX = std::max(0, (m_fbWidth * 10) / 100);
    const int maxX = std::max(minX, (m_fbWidth * 90) / 100);
    const int minY = std::max(0, (m_fbHeight * 12) / 100);
    const int maxY = std::max(minY, (m_fbHeight * 88) / 100);

    if (!m_scrollActive && m_scrollPendingY == 0) {
        const QPoint p = mapToFramebuffer(event->position().toPoint());
        m_scrollAnchorX = std::clamp(p.x(), minX, maxX);
        int startY = std::clamp(p.y(), minY, maxY);
        const int minRunway = std::max(24, m_fbHeight / 4);
        if ((fbDeltaY < 0 && startY - minY < minRunway) ||
            (fbDeltaY > 0 && maxY - startY < minRunway)) {
            startY = m_fbHeight / 2;
        }
        m_scrollCurY = startY;
    }

    const int maxPending = m_fbHeight * 2;
    m_scrollPendingY = std::clamp(m_scrollPendingY + fbDeltaY, -maxPending, maxPending);
    m_scrollIdleTicks = 0;
    if (m_scrollTimer && !m_scrollTimer->isActive()) {
        m_scrollTimer->start();
    }
    event->accept();
}

void DisplayViewport::onWheelScrollTick() {
    if (m_fbWidth <= 0 || m_fbHeight <= 0) {
        cancelWheelScroll();
        return;
    }
    const int minY = std::max(0, (m_fbHeight * 12) / 100);
    const int maxY = std::max(minY, (m_fbHeight * 88) / 100);
    const int maxStep = std::max(8, m_fbHeight / 28);

    if (m_scrollPendingY == 0) {
        if (!m_scrollActive) {
            if (m_scrollTimer) m_scrollTimer->stop();
            return;
        }
        if (++m_scrollIdleTicks >= 8) {
            m_scrollActive = false;
            m_scrollIdleTicks = 0;
            if (m_scrollTimer) m_scrollTimer->stop();
            emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 0);
        }
        return;
    }

    m_scrollIdleTicks = 0;
    if (!m_scrollActive) {
        m_scrollActive = true;
        emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 1);
        return;
    }

    const int step = std::clamp(m_scrollPendingY, -maxStep, maxStep);
    const int nextY = m_scrollCurY + step;
    if (nextY < minY || nextY > maxY) {
        const int clampedY = std::clamp(nextY, minY, maxY);
        const int consumed = clampedY - m_scrollCurY;
        if (consumed != 0) {
            m_scrollCurY = clampedY;
            m_scrollPendingY -= consumed;
            emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 1);
        }
        m_scrollActive = false;
        emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 0);
        m_scrollCurY = m_fbHeight / 2;
        return;
    }

    m_scrollCurY = nextY;
    m_scrollPendingY -= step;
    emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 1);
}

void DisplayViewport::cancelWheelScroll() {
    if (m_scrollTimer) {
        m_scrollTimer->stop();
    }
    m_scrollPendingY = 0;
    m_scrollIdleTicks = 0;
    if (m_scrollActive) {
        m_scrollActive = false;
        emit pointerEvent(m_scrollAnchorX, m_scrollCurY, 0);
    }
}

void DisplayViewport::keyPressEvent(QKeyEvent* event) {
    int k = event->key();
    const bool ctrl = (event->modifiers() & Qt::ControlModifier) != 0;
    if (k == Qt::Key_VolumeUp || (ctrl && k == Qt::Key_Up)) {
        emit hardwareKeyEvent(HardwareKey::VolumeUp, true);
        event->accept();
        return;
    } else if (k == Qt::Key_VolumeDown || (ctrl && k == Qt::Key_Down)) {
        emit hardwareKeyEvent(HardwareKey::VolumeDown, true);
        event->accept();
        return;
    } else if (k == Qt::Key_PowerOff || (ctrl && k == Qt::Key_P)) {
        emit hardwareKeyEvent(HardwareKey::Power, true);
        event->accept();
        return;
    }

    uint32_t keysym = qtKeyToKeysym(k);
    if (keysym != 0) {
        LOG_LAUNCHER_INFO("DisplayViewport: Key press -> keysym 0x{:04x}", keysym);
        emit keyEvent(keysym, true);
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void DisplayViewport::keyReleaseEvent(QKeyEvent* event) {
    int k = event->key();
    const bool ctrl = (event->modifiers() & Qt::ControlModifier) != 0;
    if (k == Qt::Key_VolumeUp || (ctrl && k == Qt::Key_Up)) {
        emit hardwareKeyEvent(HardwareKey::VolumeUp, false);
        event->accept();
        return;
    } else if (k == Qt::Key_VolumeDown || (ctrl && k == Qt::Key_Down)) {
        emit hardwareKeyEvent(HardwareKey::VolumeDown, false);
        event->accept();
        return;
    } else if (k == Qt::Key_PowerOff || (ctrl && k == Qt::Key_P)) {
        emit hardwareKeyEvent(HardwareKey::Power, false);
        event->accept();
        return;
    }

    uint32_t keysym = qtKeyToKeysym(k);
    if (keysym != 0) {
        LOG_LAUNCHER_INFO("DisplayViewport: Key release -> keysym 0x{:04x}", keysym);
        emit keyEvent(keysym, false);
        event->accept();
        return;
    }
    QWidget::keyReleaseEvent(event);
}

void DisplayViewport::focusOutEvent(QFocusEvent* event) {
    cancelWheelScroll();
    m_leftMouseDown = false;
    emit keyEvent(0xffe1, false);
    QWidget::focusOutEvent(event);
}

void DisplayViewport::paintEvent(QPaintEvent* event) {
    Q_UNUSED(event);
    if (usingRhiCanvas()) {
        return;
    }
    QPainter painter(this);
    paintSurface(painter, size());
}

void DisplayViewport::paintSurface(QPainter& painter, const QSize& widgetSize) {
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);

    if (m_borderlessMode) {
        painter.save();
        painter.setCompositionMode(QPainter::CompositionMode_Source);
        painter.fillRect(QRect(QPoint(0, 0), widgetSize), Qt::transparent);
        painter.restore();
    } else {
        painter.fillRect(QRect(QPoint(0, 0), widgetSize), QColor("#1E1E1E"));
    }

    QMutexLocker locker(&m_frameMutex);
    const QRectF phoneRect = phoneRectLocked(widgetSize);
    const QSize phoneSize(qRound(phoneRect.width()), qRound(phoneRect.height()));
    const qreal x = phoneRect.x();
    const qreal y = phoneRect.y();

    const QColor screenBg(7, 9, 14, 255);
    painter.setOpacity(1.0);

    if (m_borderlessMode) {
        const QRectF chassisRect = phoneRect.adjusted(-10.0, -10.0, 10.0, 10.0);
        painter.setPen(QPen(QColor("#5C6B84"), 2.0));
        painter.setBrush(QColor(32, 36, 46, 255));
        painter.drawRoundedRect(chassisRect, 28.0, 28.0);
        painter.setPen(QPen(QColor(17, 19, 25, 255), 1.0));
        painter.setBrush(screenBg);
        painter.drawRoundedRect(phoneRect.adjusted(-1.0, -1.0, 1.0, 1.0), 20.0, 20.0);
    } else {
        painter.setPen(QPen(QColor("#6D7F9A"), 3.0));
        painter.setBrush(screenBg);
        painter.drawRoundedRect(phoneRect.adjusted(-4, -4, 4, 4), 24.0, 24.0);
    }

    QPainterPath clipPath;
    clipPath.addRoundedRect(phoneRect, 19.0, 19.0);
    painter.save();
    painter.setClipPath(clipPath);
    painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
    painter.fillRect(phoneRect, screenBg);

    if (!m_currentFrame.isNull()) {
        const QSize imgSize = m_currentFrame.size().scaled(phoneSize, Qt::KeepAspectRatio);
        const int ix = (widgetSize.width() - imgSize.width()) / 2;
        const int iy = (widgetSize.height() - imgSize.height()) / 2;
        painter.drawImage(QRect(ix, iy, imgSize.width(), imgSize.height()), m_currentFrame);
    } else {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#1B1E24"));
        painter.drawRoundedRect(QRectF(x + phoneSize.width() * 0.38, y + 12,
                                       phoneSize.width() * 0.24, 5), 2.5, 2.5);

        painter.setPen(QColor("#ADB4C0"));
        painter.setFont(QFont("Segoe UI", 11, QFont::DemiBold));
        painter.drawText(phoneRect.adjusted(12, 0, -12, -16), Qt::AlignCenter,
                         "Android Display");
        painter.setPen(QColor("#6D7F9A"));
        painter.setFont(QFont("Segoe UI", 9));
        painter.drawText(phoneRect.adjusted(12, 22, -12, 0), Qt::AlignCenter,
                         "Launch VM to stream framebuffer");
    }
    painter.restore();
}
