/* gpu_hlsl_pixel_test.c -- ps_comb on D3D11's software device (WARP).
 *
 * gpu_hlsl_test.c checks the shaders' text; here the D3D compiler takes it and
 * the pixel shader draws. A clip-plane stage has to drop a pixel by the signs
 * of its four coordinates, one bit of SET_SHADER_CLIP_PLANE_MODE for each (the
 * executor's rc_stage_fetch), and otherwise read as zero.
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>

#include "gpu_hlsl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_fail;

#define CHECK(c) do { if (!(c)) { s_fail = 1; \
    printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* A triangle over the target with one coordinate, ps_fill's constant, in all
 * four stages, and a diffuse colour of (0.2, 0.4, 0.6, 1). */
static const char k_vs[] =
"VOut vs_test(uint id : SV_VertexID) {\n"
"  float2 p = float2((id << 1) & 2, id & 2);\n"
"  VOut o = (VOut)0;\n"
"  o.pos = float4(p * float2(2, -2) + float2(-1, 1), 0.5, 1);\n"
"  o.clip = 1;\n"
"  o.d0 = float4(0.2, 0.4, 0.6, 1);\n"
"  o.t0 = fill; o.t1 = fill; o.t2 = fill; o.t3 = fill;\n"
"  return o;\n"
"}\n";

static ID3D11Device *s_dev;
static ID3D11DeviceContext *s_ctx;
static ID3D11Texture2D *s_rt, *s_read;
static ID3D11RenderTargetView *s_rtv;
static ID3D11Buffer *s_cb;

static ID3DBlob *compile(const char *src, const char *entry, const char *target)
{
    ID3DBlob *code = NULL, *err = NULL;
    HRESULT hr = D3DCompile(src, strlen(src), "pipeline", NULL, NULL, entry, target,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr))
        printf("%s: %s\n", entry, err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
    if (err)
        ID3D10Blob_Release(err);
    return code;
}

static int setup(void)
{
    const char *pipe = gpu_hlsl_pipeline();
    size_t n = strlen(pipe) + sizeof k_vs;
    char *src = (char *)malloc(n);
    ID3DBlob *vs, *ps;
    ID3D11VertexShader *v = NULL;
    ID3D11PixelShader *p = NULL;
    D3D11_TEXTURE2D_DESC t;
    D3D11_BUFFER_DESC b;
    D3D11_VIEWPORT vp = { 0, 0, 1, 1, 0, 1 };

    if (!src)
        return 0;
    strcpy(src, pipe);
    strcat(src, k_vs);
    if (FAILED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0,
                                 D3D11_SDK_VERSION, &s_dev, NULL, &s_ctx)))
        return 0;
    vs = compile(src, "vs_test", "vs_5_0");
    ps = compile(src, "ps_comb", "ps_5_0");
    free(src);
    if (!vs || !ps)
        return 0;
    memset(&t, 0, sizeof t);
    t.Width = t.Height = t.MipLevels = t.ArraySize = 1;
    t.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    t.SampleDesc.Count = 1;
    t.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &t, NULL, &s_rt)))
        return 0;
    t.BindFlags = 0;
    t.Usage = D3D11_USAGE_STAGING;
    t.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    memset(&b, 0, sizeof b);
    b.ByteWidth = sizeof(GpuCombCB);
    b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    if (FAILED(ID3D11Device_CreateTexture2D(s_dev, &t, NULL, &s_read))
        || FAILED(ID3D11Device_CreateRenderTargetView(s_dev, (ID3D11Resource *)s_rt, NULL, &s_rtv))
        || FAILED(ID3D11Device_CreateBuffer(s_dev, &b, NULL, &s_cb))
        || FAILED(ID3D11Device_CreateVertexShader(s_dev, ID3D10Blob_GetBufferPointer(vs),
                                                  ID3D10Blob_GetBufferSize(vs), NULL, &v))
        || FAILED(ID3D11Device_CreatePixelShader(s_dev, ID3D10Blob_GetBufferPointer(ps),
                                                 ID3D10Blob_GetBufferSize(ps), NULL, &p)))
        return 0;
    ID3D11DeviceContext_IASetPrimitiveTopology(s_ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(s_ctx, v, NULL, 0);
    ID3D11DeviceContext_PSSetShader(s_ctx, p, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(s_ctx, 1, 1, &s_cb);
    ID3D11DeviceContext_PSSetConstantBuffers(s_ctx, 1, 1, &s_cb);
    ID3D11DeviceContext_RSSetViewports(s_ctx, 1, &vp);
    ID3D11DeviceContext_OMSetRenderTargets(s_ctx, 1, &s_rtv, NULL);
    return 1;
}

/* The pixel after a draw over a target cleared to 0: R in bits 0-7. */
static uint32_t pixel(const GpuCombCB *c)
{
    static const float zero[4];
    D3D11_MAPPED_SUBRESOURCE m;
    uint32_t v = 0xDEADBEEFu;

    ID3D11DeviceContext_ClearRenderTargetView(s_ctx, s_rtv, zero);
    ID3D11DeviceContext_UpdateSubresource(s_ctx, (ID3D11Resource *)s_cb, 0, NULL, c, 0, 0);
    ID3D11DeviceContext_Draw(s_ctx, 3, 0);
    ID3D11DeviceContext_CopyResource(s_ctx, (ID3D11Resource *)s_read, (ID3D11Resource *)s_rt);
    if (SUCCEEDED(ID3D11DeviceContext_Map(s_ctx, (ID3D11Resource *)s_read, 0, D3D11_MAP_READ, 0, &m))) {
        memcpy(&v, m.pData, 4);
        ID3D11DeviceContext_Unmap(s_ctx, (ID3D11Resource *)s_read, 0);
    }
    return v;
}

int main(void)
{
    static const float val[3] = { -0.25f, 0.0f, 0.25f };
    const uint32_t diffuse = 0xFF996633u;         /* (0.2, 0.4, 0.6, 1) */
    uint32_t st, mode, k, drawn = 0, dropped = 0, wrong = 0;
    GpuCombCB c;

    if (!setup()) {
        printf("FAIL: no software device, or the shaders do not compile\n");
        return 1;
    }
    for (st = 0; st < 4; st++) {
        /* One stage: diffuse * 1 + texture `st` * 1, into spare 0. */
        memset(&c, 0, sizeof c);
        c.misc[0] = 1;
        c.cw[0][0] = 0x04200020u | (0x08u + st) << 8;
        c.cw[0][1] = 0xC00;
        c.cw[0][2] = 0x14300000u;
        c.cw[0][3] = 0x0C0;
        c.misc[3] = 4u << (5 * st);               /* pass-through: the sum shows it */
        c.fill[0] = c.fill[1] = c.fill[2] = c.fill[3] = 0.2f;
        CHECK(pixel(&c) == 0xFFCC9966u);

        c.misc[3] = 5u << (5 * st);               /* clip plane */
        for (mode = 0; mode < 16; mode++) {
            for (k = 0; k < 81; k++) {
                uint32_t j, n = k, cut = 0, got;

                for (j = 0; j < 4; j++, n /= 3) {
                    c.fill[j] = val[n % 3];
                    cut |= ((mode >> j) & 1) ? n % 3 >= 1 : n % 3 == 0;
                }
                /* the other stages' bits are the opposite, and not used */
                for (j = 0; j < 4; j++)
                    c.texon[j] = GPU_STAGE_CLIP((0x1111u * (mode ^ 15)) ^ (15u << (4 * st)), j);
                got = pixel(&c);
                cut ? dropped++ : drawn++;
                if (got != (cut ? 0u : diffuse) && wrong++ < 4)
                    printf("  stage %u mode %X at %g %g %g %g: %08X\n", st, mode,
                           c.fill[0], c.fill[1], c.fill[2], c.fill[3], got);
            }
        }
    }
    printf("  %u pixels drawn, %u dropped, %u wrong\n", drawn, dropped, wrong);
    /* A clear bit keeps 0 and above (2 of the 3 values), a set one below 0. */
    CHECK(wrong == 0 && drawn == 4 * 81 && dropped == 4 * 15 * 81);
    printf(s_fail ? "FAIL\n" : "PASS\n");
    return s_fail;
}
