/* F1 "SMAA anti-aliasing" for the D3D11 back end: SMAA 1x, Ultra preset (iryoku/smaa, MIT; the
 * reference shader, its licence and the AreaTex/SearchTex tables are in third_party/smaa). Included by
 * backend_d3d11.c just before present_aspect, which runs it on the game image at its render
 * resolution, before the picture is scaled to the window and the F1 overlay goes on top:
 *   1. luma edge detection        game image -> edges (RG8)
 *   2. blending weights           edges + AreaTex + SearchTex -> weights (RGBA8)
 *   3. neighbourhood blending     game image + weights -> output (the game's format)
 * Every pass draws one full-screen triangle at the image's own size, so nothing moves by a pixel. */
#include "../third_party/smaa/smaa_shader.h"
#include "../third_party/smaa/AreaTex.h"
#include "../third_party/smaa/SearchTex.h"

static const char k_smaa_head[] =
"#define SMAA_CUSTOM_SL 1\n"
"#define SMAA_PRESET_ULTRA 1\n"
"cbuffer SM : register(b0) { float4 SMAA_RT_METRICS; };\n"
"SamplerState LinearSampler : register(s0);\n"
"SamplerState PointSampler : register(s1);\n"
"#define SMAATexture2D(tex) Texture2D tex\n"
"#define SMAATexturePass2D(tex) tex\n"
"#define SMAASampleLevelZero(tex, coord) tex.SampleLevel(LinearSampler, coord, 0)\n"
"#define SMAASampleLevelZeroPoint(tex, coord) tex.SampleLevel(PointSampler, coord, 0)\n"
"#define SMAASampleLevelZeroOffset(tex, coord, offset) tex.SampleLevel(LinearSampler, coord, 0, offset)\n"
"#define SMAASample(tex, coord) tex.Sample(LinearSampler, coord)\n"
"#define SMAASamplePoint(tex, coord) tex.Sample(PointSampler, coord)\n"
"#define SMAASampleOffset(tex, coord, offset) tex.Sample(LinearSampler, coord, offset)\n"
"#define SMAA_FLATTEN [flatten]\n"
"#define SMAA_BRANCH [branch]\n";

static const char k_smaa_tail[] =
"Texture2D T0 : register(t0);\n"
"Texture2D T1 : register(t1);\n"
"Texture2D T2 : register(t2);\n"
"float2 fs_tri(uint id, out float4 pos) { float2 p = float2((id << 1) & 2, id & 2);\n"
"  pos = float4(p * float2(2, -2) + float2(-1, 1), 0, 1); return p; }\n"
"void vs_e(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0,\n"
"  out float4 o0 : TEXCOORD1, out float4 o1 : TEXCOORD2, out float4 o2 : TEXCOORD3) {\n"
"  float4 o[3]; uv = fs_tri(id, pos); SMAAEdgeDetectionVS(uv, o); o0 = o[0]; o1 = o[1]; o2 = o[2]; }\n"
"float4 ps_e(float4 pos : SV_Position, float2 uv : TEXCOORD0,\n"
"  float4 o0 : TEXCOORD1, float4 o1 : TEXCOORD2, float4 o2 : TEXCOORD3) : SV_Target {\n"
"  float4 o[3] = { o0, o1, o2 }; return float4(SMAALumaEdgeDetectionPS(uv, o, T0), 0, 0); }\n"
"void vs_b(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0, out float2 pix : TEXCOORD1,\n"
"  out float4 o0 : TEXCOORD2, out float4 o1 : TEXCOORD3, out float4 o2 : TEXCOORD4) {\n"
"  float4 o[3]; uv = fs_tri(id, pos); SMAABlendingWeightCalculationVS(uv, pix, o); o0 = o[0]; o1 = o[1]; o2 = o[2]; }\n"
"float4 ps_b(float4 pos : SV_Position, float2 uv : TEXCOORD0, float2 pix : TEXCOORD1,\n"
"  float4 o0 : TEXCOORD2, float4 o1 : TEXCOORD3, float4 o2 : TEXCOORD4) : SV_Target {\n"
"  float4 o[3] = { o0, o1, o2 }; return SMAABlendingWeightCalculationPS(uv, pix, o, T0, T1, T2, float4(0, 0, 0, 0)); }\n"
"void vs_n(uint id : SV_VertexID, out float4 pos : SV_Position, out float2 uv : TEXCOORD0, out float4 o0 : TEXCOORD1) {\n"
"  uv = fs_tri(id, pos); SMAANeighborhoodBlendingVS(uv, o0); }\n"
"float4 ps_n(float4 pos : SV_Position, float2 uv : TEXCOORD0, float4 o0 : TEXCOORD1) : SV_Target {\n"
"  return float4(SMAANeighborhoodBlendingPS(uv, o0, T0, T1).rgb, 1.0); }\n";

typedef struct { ID3D11Texture2D *tex; ID3D11RenderTargetView *rtv; ID3D11ShaderResourceView *srv; } SmaaSurf;
static struct {
    int fail;
    ID3D11VertexShader *vs[3];
    ID3D11PixelShader *ps[3];
    ID3D11SamplerState *smp[2];          /* linear, point */
    ID3D11Buffer *cb;
    ID3D11ShaderResourceView *area, *search;
    SmaaSurf edges, weights, out;
    uint32_t w, h;
} s_smaa;

static void smaa_surf_free(SmaaSurf *s)
{
    if (s->srv) ID3D11ShaderResourceView_Release(s->srv);
    if (s->rtv) ID3D11RenderTargetView_Release(s->rtv);
    if (s->tex) ID3D11Texture2D_Release(s->tex);
    s->srv = NULL; s->rtv = NULL; s->tex = NULL;
}

static int smaa_tex(DXGI_FORMAT f, uint32_t w, uint32_t h, const void *data, UINT pitch, int rt,
                    ID3D11Texture2D **tex, ID3D11RenderTargetView **rtv, ID3D11ShaderResourceView **srv)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA sd;
    memset(&td, 0, sizeof td);
    td.Width = w; td.Height = h; td.MipLevels = td.ArraySize = 1;
    td.Format = f; td.SampleDesc.Count = 1;
    td.Usage = data ? D3D11_USAGE_IMMUTABLE : D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (rt ? D3D11_BIND_RENDER_TARGET : 0);
    sd.pSysMem = data; sd.SysMemPitch = pitch; sd.SysMemSlicePitch = 0;
    *tex = NULL;
    if (FAILED(ID3D11Device_CreateTexture2D(g.dev, &td, data ? &sd : NULL, tex))) { *tex = NULL; return 0; }
    if (FAILED(ID3D11Device_CreateShaderResourceView(g.dev, (ID3D11Resource *)*tex, NULL, srv))) { *srv = NULL; return 0; }
    if (rt && FAILED(ID3D11Device_CreateRenderTargetView(g.dev, (ID3D11Resource *)*tex, NULL, rtv))) { *rtv = NULL; return 0; }
    return 1;
}

/* The shaders and lookup tables, once. 0: SMAA cannot run here (logged once; the picture is shown without it). */
static int smaa_init(void)
{
    static const char *const vse[3] = { "vs_e", "vs_b", "vs_n" }, *const pse[3] = { "ps_e", "ps_b", "ps_n" };
    char *src;
    size_t n0 = sizeof k_smaa_head - 1, n1 = sizeof k_smaa_src - 1, n2 = sizeof k_smaa_tail - 1;
    D3D11_SAMPLER_DESC sd;
    D3D11_BUFFER_DESC bd;
    ID3D11Texture2D *t;
    int i, ok = 1;
    DWORD t0;

    if (s_smaa.cb) return 1;
    if (s_smaa.fail) return 0;
    s_smaa.fail = 1;
    t0 = GetTickCount();
    src = (char *)malloc(n0 + n1 + n2);
    if (!src) return 0;
    memcpy(src, k_smaa_head, n0); memcpy(src + n0, k_smaa_src, n1); memcpy(src + n0 + n1, k_smaa_tail, n2);
    for (i = 0; i < 3 && ok; i++) {
        ID3DBlob *bv = compile_hlsl_src(src, n0 + n1 + n2, vse[i], "vs_4_0");
        ID3DBlob *bp = bv ? compile_hlsl_src(src, n0 + n1 + n2, pse[i], "ps_4_0") : NULL;
        ok = bv && bp &&
             SUCCEEDED(ID3D11Device_CreateVertexShader(g.dev, ID3D10Blob_GetBufferPointer(bv), ID3D10Blob_GetBufferSize(bv), NULL, &s_smaa.vs[i])) &&
             SUCCEEDED(ID3D11Device_CreatePixelShader(g.dev, ID3D10Blob_GetBufferPointer(bp), ID3D10Blob_GetBufferSize(bp), NULL, &s_smaa.ps[i]));
        if (bv) ID3D10Blob_Release(bv);
        if (bp) ID3D10Blob_Release(bp);
    }
    free(src);
    memset(&sd, 0, sizeof sd);
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    ok = ok && SUCCEEDED(ID3D11Device_CreateSamplerState(g.dev, &sd, &s_smaa.smp[0]));
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    ok = ok && SUCCEEDED(ID3D11Device_CreateSamplerState(g.dev, &sd, &s_smaa.smp[1]));
    ok = ok && smaa_tex(DXGI_FORMAT_R8G8_UNORM, AREATEX_WIDTH, AREATEX_HEIGHT, areaTexBytes, AREATEX_PITCH, 0, &t, NULL, &s_smaa.area);
    if (ok) ID3D11Texture2D_Release(t);  /* the view keeps it */
    ok = ok && smaa_tex(DXGI_FORMAT_R8_UNORM, SEARCHTEX_WIDTH, SEARCHTEX_HEIGHT, searchTexBytes, SEARCHTEX_PITCH, 0, &t, NULL, &s_smaa.search);
    if (ok) ID3D11Texture2D_Release(t);
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DYNAMIC; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ok = ok && SUCCEEDED(ID3D11Device_CreateBuffer(g.dev, &bd, NULL, &s_smaa.cb));
    if (!ok) {
        if (s_smaa.cb) { ID3D11Buffer_Release(s_smaa.cb); s_smaa.cb = NULL; }
        logf_("SMAA: setup failed, the picture is shown without it\n");
        return 0;
    }
    s_smaa.fail = 0;
    logf_("SMAA: ready (Ultra, %lu ms)\n", (unsigned long)(GetTickCount() - t0));
    return 1;
}

static void smaa_pass(int i, SmaaSurf *dst, ID3D11ShaderResourceView *const *srv, UINT nsrv)
{
    static ID3D11ShaderResourceView *const none[3] = { NULL, NULL, NULL };
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 1, &dst->rtv, NULL);
    ID3D11DeviceContext_VSSetShader(g.ctx, s_smaa.vs[i], NULL, 0);
    ID3D11DeviceContext_PSSetShader(g.ctx, s_smaa.ps[i], NULL, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, nsrv, srv);
    ID3D11DeviceContext_Draw(g.ctx, 3, 0);
    ID3D11DeviceContext_PSSetShaderResources(g.ctx, 0, 3, none);
}

/* SMAA over r's image (srv, w x h pixels). Returns the view of the smoothed copy, or NULL (then show r as it is). */
static ID3D11ShaderResourceView *smaa_apply(ID3D11ShaderResourceView *srv, uint32_t w, uint32_t h)
{
    static const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    D3D11_MAPPED_SUBRESOURCE mp;
    D3D11_VIEWPORT vp;
    ID3D11ShaderResourceView *in[3];

    if (!w || !h || !smaa_init()) return NULL;
    if (s_smaa.w != w || s_smaa.h != h || !s_smaa.out.srv) {
        int ok;
        smaa_surf_free(&s_smaa.edges); smaa_surf_free(&s_smaa.weights); smaa_surf_free(&s_smaa.out);
        ok = smaa_tex(DXGI_FORMAT_R8G8_UNORM, w, h, NULL, 0, 1, &s_smaa.edges.tex, &s_smaa.edges.rtv, &s_smaa.edges.srv) &&
             smaa_tex(DXGI_FORMAT_R8G8B8A8_UNORM, w, h, NULL, 0, 1, &s_smaa.weights.tex, &s_smaa.weights.rtv, &s_smaa.weights.srv) &&
             smaa_tex(DXGI_FORMAT_B8G8R8A8_UNORM, w, h, NULL, 0, 1, &s_smaa.out.tex, &s_smaa.out.rtv, &s_smaa.out.srv);
        if (!ok) {
            smaa_surf_free(&s_smaa.edges); smaa_surf_free(&s_smaa.weights); smaa_surf_free(&s_smaa.out);
            s_smaa.w = s_smaa.h = 0;
            logf_("SMAA: %ux%u surfaces failed, the picture is shown without it\n", w, h);
            s_smaa.fail = 1;
            return NULL;
        }
        s_smaa.w = w; s_smaa.h = h;
    }
    if (SUCCEEDED(ID3D11DeviceContext_Map(g.ctx, (ID3D11Resource *)s_smaa.cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mp))) {
        float c[4];
        c[0] = 1.0f / (float)w; c[1] = 1.0f / (float)h; c[2] = (float)w; c[3] = (float)h;
        memcpy(mp.pData, c, sizeof c);
        ID3D11DeviceContext_Unmap(g.ctx, (ID3D11Resource *)s_smaa.cb, 0);
    }
    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width = (float)w; vp.Height = (float)h;
    vp.MinDepth = 0.0f; vp.MaxDepth = 1.0f;
    ID3D11DeviceContext_RSSetViewports(g.ctx, 1, &vp);
    ID3D11DeviceContext_RSSetState(g.ctx, NULL);
    ID3D11DeviceContext_OMSetBlendState(g.ctx, NULL, NULL, 0xFFFFFFFFu);
    ID3D11DeviceContext_OMSetDepthStencilState(g.ctx, NULL, 0);
    ID3D11DeviceContext_IASetInputLayout(g.ctx, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(g.ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_GSSetShader(g.ctx, NULL, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(g.ctx, 0, 1, &s_smaa.cb);
    ID3D11DeviceContext_PSSetConstantBuffers(g.ctx, 0, 1, &s_smaa.cb);
    ID3D11DeviceContext_PSSetSamplers(g.ctx, 0, 2, s_smaa.smp);
    /* the edge pass discards pixels with no edge, so both intermediate surfaces start each frame clear */
    ID3D11DeviceContext_ClearRenderTargetView(g.ctx, s_smaa.edges.rtv, zero);
    ID3D11DeviceContext_ClearRenderTargetView(g.ctx, s_smaa.weights.rtv, zero);
    in[0] = srv;
    smaa_pass(0, &s_smaa.edges, in, 1);
    in[0] = s_smaa.edges.srv; in[1] = s_smaa.area; in[2] = s_smaa.search;
    smaa_pass(1, &s_smaa.weights, in, 3);
    in[0] = srv; in[1] = s_smaa.weights.srv;
    smaa_pass(2, &s_smaa.out, in, 2);
    ID3D11DeviceContext_OMSetRenderTargets(g.ctx, 0, NULL, NULL);
    return s_smaa.out.srv;
}
