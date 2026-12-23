/* The Direct3D 11 D3D8 device, driven the way a title drives it: a picture
 * lands on the pixels it was meant for, and what the device hands out can be
 * used and let go of. The window stays hidden; no graphics card is needed. */
#include "d3d8_internal.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum { W = 16, H = 12 };
#define BLACK 0x000000u
#define RED   0xFF0000u
#define GREEN 0x00FF00u
#define BLUE  0x0000FFu
#define WHITE 0xFFFFFFu
#define OPAQUE_ 0xFF000000u

static IDirect3DDevice8 *dev;
static int failures;

#define CHECK(cond, ...) do { \
        if (!(cond)) { failures++; printf("FAIL %s:%d: ", __func__, __LINE__); printf(__VA_ARGS__); puts(""); fflush(stdout); } \
    } while (0)
#define D(call, ...) dev->lpVtbl->call(dev, ##__VA_ARGS__)

typedef struct { float x, y, z, rhw; DWORD color; } Vtx;              /* XYZRHW | DIFFUSE */
typedef struct { float x, y, z, rhw; DWORD color; float u, v; } TVtx; /* ... | TEX1 */

static uint32_t shot[H][W];

/* A picture as it is in the graphics card: 0xRRGGBB, top row first. */
static void shoot(ID3D11Texture2D *from)
{
    ID3D11DeviceContext *ctx = d3d8_GetD3D11Context();
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D *copy = NULL;

    memset(shot, 0xAA, sizeof(shot));
    ID3D11Texture2D_GetDesc(from, &td);
    td.BindFlags = td.MiscFlags = 0;
    td.Usage = D3D11_USAGE_STAGING;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(ID3D11Device_CreateTexture2D(d3d8_GetD3D11Device(), &td, NULL, &copy))) return;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)copy, (ID3D11Resource *)from);
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)copy, 0, D3D11_MAP_READ, 0, &m))) {
        for (UINT y = 0; y < H && y < td.Height; y++)
            for (UINT x = 0; x < W && x < td.Width; x++) {
                const BYTE *p = (const BYTE *)m.pData + y * m.RowPitch + x * 4;
                shot[y][x] = td.Format == DXGI_FORMAT_R8G8B8A8_UNORM
                           ? (uint32_t)(p[0] << 16 | p[1] << 8 | p[2])
                           : (uint32_t)(p[2] << 16 | p[1] << 8 | p[0]);
            }
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)copy, 0);
    }
    ID3D11Texture2D_Release(copy);
}

static void take_shot(void)
{
    ID3D11Texture2D *back = NULL;
    if (FAILED(IDXGISwapChain_GetBuffer(d3d8_GetSwapChain(), 0, &IID_ID3D11Texture2D, (void **)&back))) return;
    shoot(back);
    ID3D11Texture2D_Release(back);
}

/* The rectangle x1..x2, y1..y2 of the picture has one colour and the rest another. */
static int box_in_shot(int x1, int y1, int x2, int y2, uint32_t in, uint32_t out)
{
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            uint32_t want = x >= x1 && x < x2 && y >= y1 && y < y2 ? in : out;
            if (shot[y][x] != want) {
                printf("  pixel %d,%d is %06X, not %06X\n", x, y, (unsigned)shot[y][x], (unsigned)want);
                return 0;
            }
        }
    return 1;
}

static int is_box(int x1, int y1, int x2, int y2, uint32_t in, uint32_t out)
{
    take_shot();
    return box_in_shot(x1, y1, x2, y2, in, out);
}

static void clear(uint32_t rgb)
{
    D(Clear, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER, OPAQUE_ | rgb, 1.0f, 0);
}

/* Pixel x is centred on x, so pixels x1 up to x2 lie between x1-0.5 and x2-0.5. */
static float half = 0.5f;
static void box(Vtx v[4], float x1, float y1, float x2, float y2, float z, uint32_t rgb)
{
    const Vtx q[4] = {
        { x1 - half, y1 - half, z, 1.0f, OPAQUE_ | rgb }, { x2 - half, y1 - half, z, 1.0f, OPAQUE_ | rgb },
        { x2 - half, y2 - half, z, 1.0f, OPAQUE_ | rgb }, { x1 - half, y2 - half, z, 1.0f, OPAQUE_ | rgb },
    };
    memcpy(v, q, sizeof(q));
}

static void test_clear(void)
{
    const D3DRECT r[2] = { { 1, 1, 3, 2 }, { 2, 1, 5, 2 } };
    const D3DVIEWPORT8 right = { 10, 0, 6, H, 0.0f, 1.0f }, all = { 0, 0, W, H, 0.0f, 1.0f };
    Vtx v[4];
    clear(BLACK);
    D(Clear, 2, r, D3DCLEAR_TARGET, GREEN, 1.0f, 0);
    CHECK(is_box(1, 1, 5, 2, GREEN, BLACK), "Clear with rectangles");
    clear(BLACK);
    D(SetViewport, &right);
    clear(RED);
    D(SetViewport, &all);
    CHECK(is_box(10, 0, 16, H, RED, BLACK), "Clear leaves the viewport");

    /* The depth of the rectangle alone: near on the left, far on the right. */
    clear(BLACK);
    D(Clear, 1, &(D3DRECT){ 0, 0, 4, H }, D3DCLEAR_ZBUFFER, WHITE, 0.25f, 0);
    D(SetVertexShader, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    D(SetRenderState, D3DRS_CULLMODE, D3DCULL_NONE);
    box(v, 0, 0, W, H, 0.5f, BLUE);
    D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, v, sizeof(Vtx));
    CHECK(is_box(4, 0, W, H, BLUE, BLACK), "Clear of the depth in a rectangle");
}

static void test_window_surfaces(void)
{
    IDirect3DSurface8 *rt = NULL, *z = NULL, *back = NULL, *other = NULL;
    D3DSURFACE_DESC desc;
    D3DLOCKED_RECT lr;
    D3DVIEWPORT8 vp;
    Vtx v[4];

    D(GetRenderTarget, &rt);
    D(GetDepthStencilSurface, &z);
    D(GetBackBuffer, 0, 0, &back);
    CHECK(rt != NULL, "GetRenderTarget gives no surface for the window");
    CHECK(z != NULL, "GetDepthStencilSurface gives none for the window");
    CHECK(back != NULL, "GetBackBuffer");
    if (rt) {
        CHECK(rt == back, "the render target is not the back buffer");
        rt->lpVtbl->GetDesc(rt, &desc);
        CHECK(desc.Width == W && desc.Height == H, "the window is %ux%u", desc.Width, desc.Height);
    }

    /* The usual round: draw into a texture for a while, then come back. */
    clear(BLACK);
    CHECK(SUCCEEDED(D(CreateRenderTarget, 8, 6, D3DFMT_X8R8G8B8, D3DMULTISAMPLE_NONE, TRUE, &other)), "CreateRenderTarget");
    CHECK(SUCCEEDED(D(SetRenderTarget, other, NULL)), "drawing to a texture");
    D(GetViewport, &vp);
    CHECK(vp.X == 0 && vp.Y == 0 && vp.Width == 8 && vp.Height == 6, "the viewport of a new target is all of it, not %lux%lu",
          (unsigned long)vp.Width, (unsigned long)vp.Height);
    D(Clear, 0, NULL, D3DCLEAR_TARGET, OPAQUE_ | BLUE, 1.0f, 0);
    D(SetVertexShader, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    D(SetRenderState, D3DRS_CULLMODE, D3DCULL_NONE);
    box(v, 1, 1, 4, 3, 0.5f, GREEN);
    D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, v, sizeof(Vtx));
    shoot(((D3D8Surface *)other)->d3d11_texture);
    int ok = 1;
    for (int y = 0; y < 6; y++)
        for (int x = 0; x < 8; x++)
            if (shot[y][x] != (x >= 1 && x < 4 && y >= 1 && y < 3 ? GREEN : BLUE)) {
                if (ok) printf("  pixel %d,%d is %06X\n", x, y, (unsigned)shot[y][x]);
                ok = 0;
            }
    CHECK(ok, "a box drawn into a smaller texture");
    CHECK(SUCCEEDED(D(SetRenderTarget, back, z)), "going back to the window");
    D(GetViewport, &vp);
    CHECK(vp.Width == W && vp.Height == H, "the viewport back on the window");
    clear(RED);
    CHECK(is_box(0, 0, W, H, RED, RED), "still drawing into the texture");
    D(SetRenderTarget, NULL, NULL);
    clear(GREEN);
    CHECK(is_box(0, 0, W, H, GREEN, GREEN), "SetRenderTarget(NULL, NULL) is the window");
    CHECK(other && other->lpVtbl->Release(other) == 0, "a reference to the texture is left");

    /* What the title writes into the window is seen there, in its colours. */
    clear(BLUE);
    if (back && SUCCEEDED(back->lpVtbl->LockRect(back, &lr, NULL, 0))) {
        CHECK((*(uint32_t *)lr.pBits & 0xFFFFFF) == BLUE, "the window reads %06X, not %06X",
              (unsigned)(*(uint32_t *)lr.pBits & 0xFFFFFF), BLUE);
        *(uint32_t *)((BYTE *)lr.pBits + 3 * lr.Pitch + 5 * 4) = OPAQUE_ | RED;
        back->lpVtbl->UnlockRect(back);
    }
    CHECK(is_box(5, 3, 6, 4, RED, BLUE), "a pixel written into the window");
    if (rt) rt->lpVtbl->Release(rt);
    if (z) CHECK(z->lpVtbl->Release(z) == 1, "the device lost its depth buffer");
    if (back) back->lpVtbl->Release(back);
}

static void test_draw(void)
{
    static const D3DVIEWPORT8 part = { 4, 2, 8, 8, 0.0f, 1.0f }, all = { 0, 0, W, H, 0.0f, 1.0f };
    static const uint16_t quad[4] = { 100, 101, 102, 103 }, tri[6] = { 100, 101, 102, 100, 102, 103 };
    IDirect3DVertexBuffer8 *vb = NULL;
    IDirect3DIndexBuffer8 *ib = NULL;
    Vtx v[104], fan[4];
    BYTE *p;

    D(SetTexture, 0, NULL);
    D(SetRenderState, D3DRS_CULLMODE, D3DCULL_NONE);
    D(SetVertexShader, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);

    clear(BLACK);
    half = 0.0f;
    box(fan, 2, 1, 5, 3, 0.5f, RED);
    CHECK(D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, fan, sizeof(Vtx)) == 0, "draw");
    CHECK(is_box(2, 1, 5, 3, RED, BLACK), "2D vertices are pixels");
    half = 0.5f;

    clear(BLACK);
    box(fan, 2, 1, 5, 3, 0.5f, RED);
    D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, fan, sizeof(Vtx));
    CHECK(is_box(2, 1, 5, 3, RED, BLACK), "pixel centres are whole numbers");

    clear(BLACK);
    D(SetViewport, &part);
    D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, fan, sizeof(Vtx));
    D(SetViewport, &all);
    CHECK(is_box(4, 2, 5, 3, RED, BLACK), "a viewport cuts 2D vertices off, it does not move them");

    clear(BLACK);
    D(DrawPrimitiveUP, D3DPT_QUADLIST, 1, fan, sizeof(Vtx));
    CHECK(is_box(2, 1, 5, 3, RED, BLACK), "a quad");

    clear(BLACK);
    box(fan, 0, 0, 9, 9, 1.0f, BLUE);  D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, fan, sizeof(Vtx));
    box(fan, 0, 0, 9, 9, 0.0f, GREEN); D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, fan, sizeof(Vtx));
    box(fan, 0, 0, 9, 9, 0.5f, RED);   D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, fan, sizeof(Vtx));
    CHECK(is_box(0, 0, 9, 9, GREEN, BLACK), "depth of 2D vertices");

    /* Indices count from the base vertex, and only reach vertices 100 to 103. */
    memset(v, 0, sizeof(v));
    box(v + 100, 6, 4, 9, 9, 0.5f, RED);
    clear(BLACK);
    D(DrawIndexedPrimitiveUP, D3DPT_TRIANGLELIST, 100, 4, 2, tri, D3DFMT_INDEX16, v, sizeof(Vtx));
    CHECK(is_box(6, 4, 9, 9, RED, BLACK), "indexed draw whose first vertex is 100");
    clear(BLACK);
    D(DrawIndexedPrimitiveUP, D3DPT_QUADLIST, 100, 4, 1, quad, D3DFMT_INDEX16, v, sizeof(Vtx));
    CHECK(is_box(6, 4, 9, 9, RED, BLACK), "indexed quad");

    D(CreateVertexBuffer, 104 * sizeof(Vtx), 0, 0, D3DPOOL_DEFAULT, &vb);
    D(CreateIndexBuffer, 10 * sizeof(WORD), 0, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &ib);
    vb->lpVtbl->Lock(vb, 0, 0, &p, 0); memcpy(p, v, sizeof(v)); vb->lpVtbl->Unlock(vb);
    ib->lpVtbl->Lock(ib, 0, 0, &p, 0);
    for (int i = 0; i < 10; i++) ((uint16_t *)p)[i] = (uint16_t)((i < 6 ? tri[i] : quad[i - 6]) - 60);
    ib->lpVtbl->Unlock(ib);
    D(SetStreamSource, 0, vb, sizeof(Vtx));
    D(SetIndices, ib, 60);
    clear(BLACK);
    CHECK(D(DrawIndexedPrimitive, D3DPT_TRIANGLELIST, 0, 0, 0, 2) == 0, "indexed draw");
    CHECK(is_box(6, 4, 9, 9, RED, BLACK), "base vertex index");
    clear(BLACK);
    D(DrawIndexedPrimitive, D3DPT_QUADLIST, 0, 0, 6, 1);
    CHECK(is_box(6, 4, 9, 9, RED, BLACK), "indexed quad from buffers");
    clear(BLACK);
    D(DrawIndexedPrimitive, D3DPT_TRIANGLEFAN, 0, 0, 6, 2);
    CHECK(is_box(6, 4, 9, 9, RED, BLACK), "indexed fan from buffers");
    clear(BLACK);
    D(DrawPrimitive, D3DPT_QUADLIST, 100, 1);
    CHECK(is_box(6, 4, 9, 9, RED, BLACK), "quad from a vertex buffer");
    clear(BLACK);
    D(DrawPrimitive, D3DPT_TRIANGLEFAN, 100, 2);
    CHECK(is_box(6, 4, 9, 9, RED, BLACK), "fan from a vertex buffer");
    clear(BLACK);
    D(DrawIndexedPrimitive, D3DPT_TRIANGLELIST, 0, 0, 0, 2);
    CHECK(is_box(6, 4, 9, 9, RED, BLACK), "the title's own indices after a quad");
    CHECK(FAILED(D(DrawIndexedPrimitive, D3DPT_QUADLIST, 0, 0, 7, 1)), "draw past the end of the indices");

    /* Bound resources may be let go of, and Get returns a reference. */
    IDirect3DVertexBuffer8 *vb2 = NULL;
    IDirect3DIndexBuffer8 *ib2 = NULL;
    UINT stride = 0, base = 0;
    vb->lpVtbl->AddRef(vb); ib->lpVtbl->AddRef(ib);
    CHECK(vb->lpVtbl->Release(vb) == 2 && ib->lpVtbl->Release(ib) == 2, "the device does not hold what is bound");
    D(GetStreamSource, 0, &vb2, &stride);
    D(GetIndices, &ib2, &base);
    CHECK(vb2 == vb && stride == sizeof(Vtx) && ib2 == ib && base == 60, "what is bound");
    vb2->lpVtbl->Release(vb2); ib2->lpVtbl->Release(ib2);
    D(SetStreamSource, 0, NULL, 0);
    D(SetIndices, NULL, 0);
    CHECK(vb->lpVtbl->Release(vb) == 0 && ib->lpVtbl->Release(ib) == 0, "a reference is left");
    CHECK(FAILED(D(DrawPrimitive, D3DPT_TRIANGLELIST, 0, 1)), "draw without vertices");
}

/* Draw a quad of the texture over x2 by y2 pixels, black behind it. */
static void draw_tex(IDirect3DTexture8 *t, float x2, float y2, uint32_t rgb)
{
    const TVtx q[4] = {
        { -half, -half, 0, 1, OPAQUE_ | rgb, 0, 0 },           { x2 - half, -half, 0, 1, OPAQUE_ | rgb, 1, 0 },
        { x2 - half, y2 - half, 0, 1, OPAQUE_ | rgb, 1, 1 },   { -half, y2 - half, 0, 1, OPAQUE_ | rgb, 0, 1 },
    };
    clear(BLACK);
    D(SetVertexShader, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    D(SetTexture, 0, (IDirect3DBaseTexture8 *)t);
    D(DrawPrimitiveUP, D3DPT_QUADLIST, 1, q, sizeof(TVtx));
    take_shot();
}

static void fill(IDirect3DTexture8 *t, UINT level, int texels, uint32_t rgb)
{
    D3DLOCKED_RECT lr;
    t->lpVtbl->LockRect(t, level, &lr, NULL, 0);
    for (int i = 0; i < texels; i++) ((uint32_t *)lr.pBits)[i] = OPAQUE_ | rgb;
    t->lpVtbl->UnlockRect(t, level);
}

static void test_stages(void)
{
    IDirect3DTexture8 *t = NULL;
    DWORD got = 0;

    D(CreateTexture, 8, 8, 2, 0, D3DFMT_LIN_A8R8G8B8, D3DPOOL_DEFAULT, &t);
    fill(t, 0, 64, 0xFF00FF);
    fill(t, 1, 16, 0x0000FF);

    /* Nothing set: the texture times the vertex colour. */
    draw_tex(t, 8, 8, 0xFFFF00);
    CHECK(box_in_shot(0, 0, 8, 8, RED, BLACK), "a texture before any stage state is set");
    D(SetTextureStageState, 0, D3DTSS_COLOROP, D3DTOP_MODULATE);
    draw_tex(t, 8, 8, 0xFFFF00);
    CHECK(box_in_shot(0, 0, 8, 8, RED, BLACK), "texture times colour, arguments left alone");

    /* The vertex colour alone, with the texture still bound. */
    D(SetTextureStageState, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    D(SetTextureStageState, 0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
    draw_tex(t, 8, 8, 0xFFFF00);
    CHECK(box_in_shot(0, 0, 8, 8, 0xFFFF00, BLACK), "argument 1 = the vertex colour");

    /* The same without a texture, in both orders. */
    draw_tex(NULL, 8, 8, 0xFFFF00);
    CHECK(box_in_shot(0, 0, 8, 8, 0xFFFF00, BLACK), "no texture, then the vertex colour");
    D(SetTextureStageState, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    {
        const Vtx q[3] = { { -half, -half, 0, 1, OPAQUE_ | 0xFFFF00 }, { 2 * W, -half, 0, 1, OPAQUE_ | 0xFFFF00 },
                           { -half, 2 * H, 0, 1, OPAQUE_ | 0xFFFF00 } };
        clear(BLACK);
        D(SetVertexShader, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        D(DrawPrimitiveUP, D3DPT_TRIANGLELIST, 1, q, sizeof(Vtx));
        CHECK(is_box(0, 0, W, H, 0xFFFF00, BLACK), "vertex colour picked after the texture was taken away");
    }

    /* A constant colour needs no texture. */
    D(SetRenderState, D3DRS_TEXTUREFACTOR, OPAQUE_ | 0x00FFFF);
    D(SetTextureStageState, 0, D3DTSS_COLORARG1, D3DTA_TFACTOR);
    draw_tex(NULL, 8, 8, 0xFFFF00);
    CHECK(box_in_shot(0, 0, 8, 8, 0x00FFFF, BLACK), "a constant colour without a texture");

    /* A title's own setting stays. */
    D(SetTextureStageState, 0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
    D(SetTextureStageState, 0, D3DTSS_COLOROP, D3DTOP_DISABLE);
    draw_tex(t, 8, 8, 0xFFFF00);
    CHECK(box_in_shot(0, 0, 8, 8, 0xFFFF00, BLACK), "a stage that is turned off");
    D(GetTextureStageState, 0, D3DTSS_COLOROP, &got);
    CHECK(got == D3DTOP_DISABLE, "SetTexture changed the operation to %lu", (unsigned long)got);
    D(SetTextureStageState, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    D(SetTexture, 0, NULL);
    D(GetTextureStageState, 0, D3DTSS_COLOROP, &got);
    CHECK(got == D3DTOP_SELECTARG1, "taking the texture away changed the operation to %lu", (unsigned long)got);

    /* Smaller levels only when the title asks for them. */
    D(SetTextureStageState, 0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
    draw_tex(t, 4, 4, WHITE);
    CHECK(box_in_shot(0, 0, 4, 4, 0xFF00FF, BLACK), "level 1 without a mip filter");
    D(SetTextureStageState, 0, D3DTSS_MIPFILTER, D3DTEXF_POINT);
    draw_tex(t, 4, 4, WHITE);
    CHECK(box_in_shot(0, 0, 4, 4, 0x0000FF, BLACK), "level 1 with one");
    D(SetTextureStageState, 0, D3DTSS_MIPFILTER, D3DTEXF_NONE);

    /* The title lets go of a texture it still draws with. */
    t->lpVtbl->AddRef(t);
    CHECK(t->lpVtbl->Release(t) == 2, "the device does not hold the texture");
    D(SetTexture, 0, NULL);
    CHECK(t->lpVtbl->Release(t) == 0, "a reference is left");
}

static void test_stencil(void)
{
    Vtx v[4];
    /* Only what a title has to say: the masks and the test are all ones and "always". */
    D(SetTexture, 0, NULL);
    D(SetVertexShader, D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    D(Clear, 0, NULL, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL, OPAQUE_, 1.0f, 0);
    D(SetRenderState, D3DRS_STENCILENABLE, TRUE);
    D(SetRenderState, D3DRS_STENCILREF, 1);
    D(SetRenderState, D3DRS_STENCILPASS, 3 /* REPLACE */);
    box(v, 2, 2, 6, 6, 0.5f, RED);
    D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, v, sizeof(Vtx));
    D(SetRenderState, D3DRS_STENCILPASS, 1 /* KEEP */);
    D(SetRenderState, D3DRS_STENCILFUNC, D3DCMP_EQUAL);
    box(v, 0, 0, W, H, 0.5f, GREEN);
    D(DrawPrimitiveUP, D3DPT_TRIANGLEFAN, 2, v, sizeof(Vtx));
    D(SetRenderState, D3DRS_STENCILENABLE, FALSE);
    CHECK(is_box(2, 2, 6, 6, GREEN, BLACK), "the stencil buffer with the masks left alone");
}

int main(void)
{
    D3DPRESENT_PARAMETERS pp;
    IDirect3D8 *d3d = xbox_Direct3DCreate8(0), *same = NULL;
    HWND window = CreateWindowExA(0, "STATIC", "d3d8 device", WS_POPUP, 0, 0, W, H,
                                  NULL, NULL, GetModuleHandleA(NULL), NULL);

    memset(&pp, 0, sizeof(pp));
    pp.BackBufferWidth = W;
    pp.BackBufferHeight = H;
    pp.Windowed = TRUE;
    pp.hDeviceWindow = window;
    if (FAILED(d3d->lpVtbl->CreateDevice(d3d, 0, 0, window, 0, &pp, &dev))) {
        puts("SKIP: no Direct3D 11 on this host");
        return 77;
    }
    CHECK(SUCCEEDED(D(GetDirect3D, &same)) && same == d3d, "GetDirect3D");
    test_stages();
    test_clear();
    test_window_surfaces();
    test_draw();
    test_stencil();
    CHECK(D(Release) == 0 && xbox_GetD3DDevice() == NULL, "the device is still there");
    DestroyWindow(window);
    puts(failures ? "FAILED" : "OK");
    return failures != 0;
}
