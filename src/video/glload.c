#include <stdio.h>
#include "glload.h"

#define GLDEF(ret, name, args) PFN_##name name;
GLFUNCS(GLDEF)
#undef GLDEF

#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB 0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x0001
typedef HGLRC (WINAPI *PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int *);
typedef BOOL (WINAPI *PFN_wglSwapIntervalEXT)(int);
static PFN_wglSwapIntervalEXT swap_interval;

int gl_create_context(HWND hwnd, HDC *dc_out, HGLRC *rc_out)
{
    HDC dc = GetDC(hwnd);
    PIXELFORMATDESCRIPTOR pfd = { sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
                                  PFD_TYPE_RGBA, 32 };
    pfd.cDepthBits = 24;
    int pf = ChoosePixelFormat(dc, &pfd);
    if (!pf || !SetPixelFormat(dc, pf, &pfd)) { fprintf(stderr, "gl: no pixel format\n"); return 0; }
    HGLRC tmp = wglCreateContext(dc);
    wglMakeCurrent(dc, tmp);
    PFN_wglCreateContextAttribsARB create = (PFN_wglCreateContextAttribsARB)wglGetProcAddress("wglCreateContextAttribsARB");
    if (!create) { fprintf(stderr, "gl: wglCreateContextAttribsARB missing\n"); return 0; }
    const int attrs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB, 4, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                          WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB, 0 };
    HGLRC rc = create(dc, NULL, attrs);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(tmp);
    if (!rc) { fprintf(stderr, "gl: OpenGL 4.3 core context not available\n"); return 0; }
    wglMakeCurrent(dc, rc);
#define GLLOAD(ret, name, args) \
    name = (PFN_##name)wglGetProcAddress(#name); \
    if (!name) { fprintf(stderr, "gl: missing %s\n", #name); return 0; }
    GLFUNCS(GLLOAD)
#undef GLLOAD
    swap_interval = (PFN_wglSwapIntervalEXT)wglGetProcAddress("wglSwapIntervalEXT");
    *dc_out = dc;
    *rc_out = rc;
    return 1;
}

void gl_swap_interval(int n)
{
    if (swap_interval) swap_interval(n);
}
