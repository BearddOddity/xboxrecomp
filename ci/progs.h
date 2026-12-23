enum { T = 1, VI = 2, C = 3 };
#define SW(a,b,c,d) ((a) << 6 | (b) << 4 | (c) << 2 | (d))
#define XYZW SW(0,1,2,3)
#define XXXX 0
#define YYYY 0x55
#define ZZZZ 0xAA
#define WWWW 0xFF
typedef struct { int mux, reg, sw, neg; } Src;
#define R(n, s) (Src){T, n, s, 0}
#define VV(s) (Src){VI, 0, s, 0}
#define CC(s) (Src){C, 0, s, 0}
#define N (Src){0, 0, 0, 0}
static uint32_t pc;
static void ins(int mac, int ilu, Src a, Src b, Src c, int v, int cst, int td, int mm, int im, int oaddr, int om, int fromilu, int rel)
{
    uint32_t w[4] = {0};
    w[1] = (uint32_t)ilu << 25 | (uint32_t)mac << 21 | (uint32_t)cst << 13 | (uint32_t)v << 9 | (uint32_t)a.neg << 8 | (uint32_t)a.sw;
    w[2] = (uint32_t)a.reg << 28 | (uint32_t)a.mux << 26 | (uint32_t)b.neg << 25 | (uint32_t)b.sw << 17 | (uint32_t)b.reg << 13 | (uint32_t)b.mux << 11 | (uint32_t)c.neg << 10 | (uint32_t)c.sw << 2 | (uint32_t)c.reg >> 2;
    w[3] = ((uint32_t)c.reg & 3u) << 30 | (uint32_t)c.mux << 28 | (uint32_t)mm << 24 | (uint32_t)td << 20 | (uint32_t)im << 16 | (uint32_t)om << 12 | 1u << 11 | (uint32_t)oaddr << 3 | (uint32_t)fromilu << 2 | (uint32_t)rel << 1;
    nv2a_vsh_set_instruction(pc++, w);
}
static void epilogue(void)
{
    uint32_t w[4];
    ins(2, 3, R(12, XYZW), CC(XYZW), R(12, WWWW), 0, 58, 7, 0, 8, 0, 0xE, 0, 0);
    ins(4, 0, R(12, XYZW), R(1, XXXX), CC(XYZW), 0, 59, 0, 0, 0, 0, 0xE, 0, 0);
    (void)w;
}
static void finalbit(void)
{   /* the last instruction again, with FINAL */
    uint32_t w[4] = {0};
    Src a = R(12, XYZW), b = R(1, XXXX), c = CC(XYZW);
    w[1] = 4u << 21 | 59u << 13 | (uint32_t)a.sw;
    w[2] = (uint32_t)a.reg << 28 | (uint32_t)a.mux << 26 | (uint32_t)b.sw << 17 | (uint32_t)b.reg << 13 | (uint32_t)b.mux << 11 | (uint32_t)c.sw << 2;
    w[3] = (uint32_t)c.mux << 28 | 0xEu << 12 | 1u << 11 | 1u;
    nv2a_vsh_set_instruction(pc - 1, w);
}
static void prog_static(void)       /* 13 instructions: transform, one light, two texture sets, fog */
{
    int i; pc = 0;
    for (i = 0; i < 4; i++) ins(7, 0, VV(XYZW), CC(XYZW), N, 0, 96 + i, 0, 0, 0, 0, 8 >> i, 0, 0);     /* dp4 oPos.i, v0, c[96+i] */
    ins(5, 0, VV(XYZW), CC(XYZW), N, 2, 100, 2, 8, 0, 0, 0, 0, 0);           /* dp3 r2.x, v2, c100 */
    ins(10, 0, R(2, XXXX), CC(WWWW), N, 0, 100, 2, 8, 0, 0, 0, 0, 0);        /* max r2.x, r2.x, c100.w */
    ins(4, 0, R(2, XXXX), CC(XYZW), R(3, XYZW), 0, 101, 3, 0xF, 0, 0, 0, 0, 0);   /* mad r3, r2.x, c101, r3 */
    ins(2, 0, R(3, XYZW), VV(XYZW), N, 3, 0, 0, 0, 0, 3, 0xF, 0, 0);         /* mul oD0, r3, v3 */
    ins(1, 0, VV(XYZW), N, N, 9, 0, 0, 0, 0, 9, 0xC, 0, 0);                  /* mov oT0.xy, v9 */
    ins(4, 0, VV(XYZW), CC(XYZW), CC(SW(2,3,2,3)), 10, 102, 0, 0, 0, 10, 0xC, 0, 0); /* mad oT1.xy */
    ins(7, 0, VV(XYZW), CC(XYZW), N, 0, 103, 0, 0, 0, 5, 0xF, 0, 0);         /* dp4 oFog */
    epilogue(); finalbit();
}
static void prog_skinned(void)      /* 40: two bones, normal, two lights with specular, two texture sets */
{
    int i, b; pc = 0;
    for (b = 0; b < 2; b++) {
        ins(13, 0, VV(b ? YYYY : XXXX), N, N, 5, 0, 0, 0, 0, 0, 0, 0, 0);    /* arl a0.x, v5.x|y */
        for (i = 0; i < 3; i++) ins(7, 0, VV(XYZW), CC(XYZW), N, 0, i, 4 + b, 8 >> i, 0, 0, 0, 0, 1);   /* dp4 r4|5.i, v0, c[a0+i] */
        for (i = 0; i < 3; i++) ins(5, 0, VV(XYZW), CC(XYZW), N, 2, i, 6 + b, 8 >> i, 0, 0, 0, 0, 1);   /* dp3 r6|7.i, v2, c[a0+i] */
    }
    ins(2, 0, R(4, XYZW), VV(XXXX), N, 1, 0, 8, 0xE, 0, 0, 0, 0, 0);
    ins(4, 0, R(5, XYZW), VV(YYYY), R(8, XYZW), 1, 0, 8, 0xE, 0, 0, 0, 0, 0);
    ins(2, 0, R(6, XYZW), VV(XXXX), N, 1, 0, 9, 0xE, 0, 0, 0, 0, 0);
    ins(4, 0, R(7, XYZW), VV(YYYY), R(9, XYZW), 1, 0, 9, 0xE, 0, 0, 0, 0, 0);
    ins(5, 4, R(9, XYZW), R(9, XYZW), R(9, XXXX), 0, 0, 9, 1, 0, 0, 0, 0, 0); /* dp3 r9.w, r9, r9 */
    ins(0, 4, N, N, R(9, WWWW), 0, 0, 9, 0, 1, 0, 0, 0, 0);                  /* rsq r9.w */
    ins(2, 0, R(9, XYZW), R(9, WWWW), N, 0, 0, 9, 0xE, 0, 0, 0, 0, 0);
    ins(1, 0, CC(WWWW), N, N, 0, 104, 8, 1, 0, 0, 0, 0, 0);                  /* mov r8.w, 1 */
    for (i = 0; i < 4; i++) ins(7, 0, R(8, XYZW), CC(XYZW), N, 0, 96 + i, 0, 0, 0, 0, 8 >> i, 0, 0);
    for (b = 0; b < 2; b++) {
        ins(5, 0, R(9, XYZW), CC(XYZW), N, 0, 100 + b, 2, 8, 0, 0, 0, 0, 0);
        ins(5, 0, R(9, XYZW), CC(XYZW), N, 0, 105 + b, 2, 4, 0, 0, 0, 0, 0);
        ins(1, 0, CC(WWWW), N, N, 0, 105 + b, 2, 1, 0, 0, 0, 0, 0);
        ins(0, 7, N, N, R(2, XYZW), 0, 0, 2, 0, 0xF, 0, 0, 0, 0);            /* lit r2, r2 */
        ins(4, 0, R(2, YYYY), CC(XYZW), R(3, XYZW), 0, 107 + b, 3, 0xE, 0, 0, 0, 0, 0);
        ins(4, 0, R(2, ZZZZ), CC(XYZW), R(10, XYZW), 0, 109 + b, 10, 0xE, 0, 0, 0, 0, 0);
    }
    ins(3, 0, R(3, XYZW), N, CC(XYZW), 0, 111, 0, 0, 0, 3, 0xF, 0, 0);       /* add oD0 */
    ins(1, 0, R(10, XYZW), N, N, 0, 0, 0, 0, 0, 4, 0xF, 0, 0);               /* mov oD1 */
    ins(1, 0, VV(XYZW), N, N, 9, 0, 0, 0, 0, 9, 0xC, 0, 0);
    ins(1, 0, VV(XYZW), N, N, 10, 0, 0, 0, 0, 10, 0xC, 0, 0);
    epilogue(); finalbit();
}
