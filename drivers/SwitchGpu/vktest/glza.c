/*
 * glza: OpenGL test for Mesa WGL + Zink on Mesa NVK (GM20B).
 * Put Mesa's opengl32.dll + libgallium_wgl.dll (+ libz-1.dll) next to this
 * exe and set GALLIUM_DRIVER=zink. In an 800x480 window:
 *   1. one red/green/blue triangle in a 256x256 viewport, read back with
 *      glReadPixels and checked at 7 pixels (same picture as H4/H6)
 *   2. a turning triangle for 600 frames (SwapBuffers), then the frame rate
 * Prints GL_VENDOR/RENDERER/VERSION and "GLZ RESULT PASS" when both pass.
 * SPDX-License-Identifier: MIT
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define WIDTH 800
#define HEIGHT 480
#define FRAMES 600

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
   if (m == WM_CLOSE) {
      PostQuitMessage(0);
      return 0;
   }
   return DefWindowProcA(h, m, w, l);
}

static void triangle(float c, float s, float aspect)
{
   static const float p[3][2] = { { 0.0f, 0.8f }, { 0.8f, -0.8f }, { -0.8f, -0.8f } };
   static const float col[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
   glBegin(GL_TRIANGLES);
   for (int i = 0; i < 3; i++) {
      float x = p[i][0] * c - p[i][1] * s, y = p[i][0] * s + p[i][1] * c;
      glColor3f(col[i][0], col[i][1], col[i][2]);
      glVertex2f(x / aspect, y);
   }
   glEnd();
}

int main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   WNDCLASSA wc = { 0 };
   wc.style = CS_OWNDC;
   wc.lpfnWndProc = wndproc;
   wc.hInstance = GetModuleHandleA(NULL);
   wc.lpszClassName = "glza";
   wc.hCursor = LoadCursor(NULL, IDC_ARROW);
   RegisterClassA(&wc);
   RECT r = { 0, 0, WIDTH, HEIGHT };
   AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
   HWND hwnd = CreateWindowA("glza", "OpenGL on GM20B (Mesa Zink + NVK)", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 60, 60,
                             r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
   HDC dc = GetDC(hwnd);
   PIXELFORMATDESCRIPTOR pfd = { sizeof(pfd), 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER, PFD_TYPE_RGBA, 32 };
   pfd.cDepthBits = 24;
   pfd.iLayerType = PFD_MAIN_PLANE;
   int pf = ChoosePixelFormat(dc, &pfd);
   if (!pf || !SetPixelFormat(dc, pf, &pfd)) {
      printf("GLZ: pixel format failed (%lu)\nGLZ RESULT FAIL\n", GetLastError());
      return 1;
   }
   HGLRC rc = wglCreateContext(dc);
   if (!rc || !wglMakeCurrent(dc, rc)) {
      printf("GLZ: wglCreateContext/MakeCurrent failed (%lu)\nGLZ RESULT FAIL\n", GetLastError());
      return 1;
   }
   char path[MAX_PATH] = "?";
   GetModuleFileNameA(GetModuleHandleA("opengl32.dll"), path, sizeof(path));
   printf("GLZ: opengl32.dll = %s\n", path);
   printf("GLZ: GL_VENDOR   = %s\n", (const char *)glGetString(GL_VENDOR));
   printf("GLZ: GL_RENDERER = %s\n", (const char *)glGetString(GL_RENDERER));
   printf("GLZ: GL_VERSION  = %s\n", (const char *)glGetString(GL_VERSION));

   /* 1. static triangle, read back */
   glViewport(0, 0, 256, 256);
   glDisable(GL_DEPTH_TEST);
   glClearColor(0.0f, 0.0f, 0.25f, 1.0f);
   glClear(GL_COLOR_BUFFER_BIT);
   triangle(1.0f, 0.0f, 1.0f);
   glFinish();
   static unsigned char pix[256 * 256 * 4];
   glReadPixels(0, 0, 256, 256, GL_RGBA, GL_UNSIGNED_BYTE, pix);
   struct { int x, y, kind; } pts[] = {
      { 3, 3, 0 }, { 252, 3, 0 }, { 128, 250, 0 }, { 128, 36, 1 }, { 220, 224, 2 }, { 36, 224, 3 }, { 128, 150, 4 },
   };
   int ok1 = 1;
   for (unsigned i = 0; i < sizeof(pts) / sizeof(pts[0]); i++) {
      const unsigned char *p = pix + ((size_t)(255 - pts[i].y) * 256 + pts[i].x) * 4;   /* GL rows start at the bottom */
      int R = p[0], G = p[1], B = p[2], good;
      switch (pts[i].kind) {
      case 0: good = R == 0 && G == 0 && B >= 62 && B <= 66; break;
      case 1: good = R > 180 && G < 60 && B < 60; break;
      case 2: good = G > 180 && R < 60 && B < 60; break;
      case 3: good = B > 180 && R < 60 && G < 60; break;
      default: good = R + G + B >= 250 && R + G + B <= 260 && R > 20 && G > 20 && B > 20; break;
      }
      printf("GLZ:   pixel (%3d,%3d) = %3d %3d %3d %s\n", pts[i].x, pts[i].y, R, G, B, good ? "OK" : "WRONG");
      ok1 &= good;
   }
   printf("GLZ: triangle %s\n", ok1 ? "OK" : "FAILED");

   /* 2. turning triangle in the window */
   glViewport(0, 0, WIDTH, HEIGHT);
   glClearColor(0.05f, 0.05f, 0.2f, 1.0f);
   LARGE_INTEGER f, t0, t1;
   QueryPerformanceFrequency(&f);
   QueryPerformanceCounter(&t0);
   int frame = 0;
   MSG msg;
   while (frame < FRAMES) {
      while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
         if (msg.message == WM_QUIT)
            frame = FRAMES;
         TranslateMessage(&msg);
         DispatchMessageA(&msg);
      }
      if (frame >= FRAMES)
         break;
      float a = frame * 0.03f;
      glClear(GL_COLOR_BUFFER_BIT);
      triangle(cosf(a), sinf(a), (float)WIDTH / HEIGHT);
      if (!SwapBuffers(dc)) {
         printf("GLZ: SwapBuffers failed at frame %d (%lu)\n", frame, GetLastError());
         break;
      }
      frame++;
   }
   QueryPerformanceCounter(&t1);
   double sec = (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart;
   GLenum err = glGetError();
   printf("GLZ: %d frames in %.1f s = %.1f fps (%dx%d), glGetError 0x%x\n", frame, sec, sec > 0 ? frame / sec : 0.0,
          WIDTH, HEIGHT, err);
   int ok2 = frame == FRAMES && err == GL_NO_ERROR;
   wglMakeCurrent(NULL, NULL);
   wglDeleteContext(rc);
   ReleaseDC(hwnd, dc);
   DestroyWindow(hwnd);
   printf("GLZ RESULT %s\n", ok1 && ok2 ? "PASS" : "FAIL");
   return ok1 && ok2 ? 0 : 1;
}
