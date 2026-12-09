// render_knob_icon: the KernAmp application icon, rendered from the panel's own knob code.
//
// The icon is the amp's GAIN knob with its LED ring -- the drawing ops of
// RackPanel::DrawKnob / RackPanel::led (vst/KernAmp/panel/RackPanel.cpp) for the GAIN knob
// definition ({ d = 52, ticks = 0, ring = true, detent = false }; kKnobs[kGain]) -- drawn at
// icon scale on a transparent background.  This is the same artwork the app shows, not a
// lookalike: the fluted cap, the black flared skirt, the dark position mark and the eleven
// ring LEDs (green(0.78, 0.55) = hue 156, the panel's green) are ported verbatim, with the
// PWM flicker frozen (k = 1) so the render is deterministic.
//
// The knobs' drop shadow onto the panel face is dropped for the icon (a floating soft shadow
// reads as dirt on a transparent background; the opaque black skirt grounds the cap without
// it); --shadow keeps it for comparison.
//
// Alpha: GLX gives no alpha channel to read back, so the knob is rendered twice, once over
// pure black and once over pure white.  With straight-alpha compositing (what NanoVG's
// premultiplied pipeline implements in the framebuffer), each pixel satisfies
//   P_bg = a * F + (1 - a) * bg          (per channel)
// so the packer recovers exact alpha and un-premultiplied colour from the two PPMs
// (tools/gen_app_icon.py).
//
// Build (not part of the plug-in build; a local, Linux-only tool -- the same
// Xvfb + GLX + NanoVG GL2 route the render harnesses in the project's dev notes use):
//   gcc -std=c99 -O2 -c -o /tmp/nanovg_kicon.o -DGL_GLEXT_PROTOTYPES \
//       -I<iPlug2>/Dependencies/IGraphics/NanoVG/src <iPlug2>/Dependencies/IGraphics/NanoVG/src/nanovg.c
//   g++ -std=c++17 -O2 -o render_knob_icon render_knob_icon.cpp /tmp/nanovg_kicon.o \
//       -DGL_GLEXT_PROTOTYPES -DGLX_GLXEXT_PROTOTYPES \
//       -I<iPlug2>/Dependencies/IGraphics/NanoVG/src -I<GL headers> -lGL -lX11
// and run under Xvfb (a stencil-buffer visual is required by NanoVG's strokes):
//   xvfb-run -a -s "-screen 0 1024x1024x24" ./render_knob_icon 1024 0.64 black /tmp/knob_black.ppm
//   xvfb-run -a -s "-screen 0 1024x1024x24" ./render_knob_icon 1024 0.64 white /tmp/knob_white.ppm
// then: python3 tools/gen_app_icon.py /tmp/knob_black.ppm /tmp/knob_white.ppm \
//           --resources <KernAmp>/resources --preview <preview dir>
//
// usage: render_knob_icon <size px> <value 0..1> <black|white> <out.ppm> [--shadow] [--led F] [--glow F] [--ring F] [--mark F]
#include <X11/Xlib.h>
#include <GL/gl.h>          // nanovg_gl.h expects the GL headers in scope, not the other way round
#include <GL/glx.h>

#include "nanovg.h"
#define NANOVG_GL2_IMPLEMENTATION
#include "nanovg_gl.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

// ---------------------------------------------------------------- drawing (RackPanel.cpp ports)
namespace {

constexpr float kPi = 3.14159265358979f;

// RackPanel.cpp:112/113 -- one hue for every green on the panel
constexpr float kGreenHue = 156.f;
uint32_t green(float sat, float light) {   // HSL, hue kGreenHue
  const float c = (1.f - std::fabs(2.f * light - 1.f)) * sat, hp = kGreenHue / 60.f;
  const float x = c * (1.f - std::fabs(std::fmod(hp, 2.f) - 1.f)), m = light - c / 2;
  float r = 0, g = 0, b = 0;
  if (hp < 1) { r = c; g = x; } else if (hp < 2) { r = x; g = c; } else if (hp < 3) { g = c; b = x; }
  else if (hp < 4) { g = x; b = c; } else if (hp < 5) { r = x; b = c; } else { r = c; b = x; }
  auto u8 = [](float v) { return (uint32_t)std::lround(std::max(0.f, std::min(1.f, v)) * 255.f); };
  return u8(r + m) << 16 | u8(g + m) << 8 | u8(b + m);
}

// RackPanel.cpp:188
NVGcolor rgba(uint32_t rgb, float a = 1.f) {
  return nvgRGBAf(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a);
}

// RackPanel.cpp:193 -- soft drop shadow under a rounded rect
void shadow(NVGcontext* vg, float x, float y, float w, float h, float r, float blur, float dy, float alpha) {
  NVGpaint p = nvgBoxGradient(vg, x, y + dy, w, h, r, blur, nvgRGBAf(0, 0, 0, alpha), nvgRGBAf(0, 0, 0, 0));
  nvgBeginPath(vg);
  nvgRect(vg, x - blur * 2, y - blur * 2 + dy, w + blur * 4, h + blur * 4);
  nvgFillPaint(vg, p);
  nvgFill(vg);
}

// RackPanel.cpp:217 -- an LED: a small domed lens. Off it is milky grey, lit it takes the
// module colour with a white-hot core and a soft bloom.
// glowScale / ledScale: icon-only size knobs for the tiniest sizes (16/24 px), where the
// bloom (3.2 x the lens radius, i.e. nearly the full LED-to-LED spacing) would merge the
// ring into one green smear -- standard size-aware icon simplification, defaults 1 = the UI.
void led(NVGcontext* vg, float cx, float cy, float r, bool on, uint32_t rgb, float k, float glowScale) {
  if (on) {   // k: PWM brightness (pwm()); frozen to 1 for the icon
    NVGpaint glow = nvgRadialGradient(vg, cx, cy, r * 0.6f, r * 3.2f * glowScale, rgba(rgb, 0.5f * k * k), rgba(rgb, 0.f));
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r * 3.2f * glowScale); nvgFillPaint(vg, glow); nvgFill(vg);
    const NVGcolor base = nvgLerpRGBA(nvgLerpRGBA(rgba(rgb), nvgRGBf(0, 0, 0), 0.45f), rgba(rgb), k);
    const NVGcolor hot = nvgLerpRGBA(base, nvgRGBf(1, 1, 1), 0.6f * k);
    NVGpaint lens = nvgRadialGradient(vg, cx - r * 0.15f, cy - r * 0.2f, 0, r * 1.05f, hot, base);
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r); nvgFillPaint(vg, lens); nvgFill(vg);
  } else {
    NVGpaint lens = nvgRadialGradient(vg, cx - r * 0.25f, cy - r * 0.3f, 0, r * 1.15f,
                                      nvgRGBf(0.66f, 0.68f, 0.67f), nvgRGBf(0.30f, 0.31f, 0.31f));
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r); nvgFillPaint(vg, lens); nvgFill(vg);
  }
  nvgBeginPath(vg); nvgCircle(vg, cx, cy, r);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.75f)); nvgStrokeWidth(vg, r * 0.2f); nvgStroke(vg);
  nvgBeginPath(vg); nvgEllipse(vg, cx - r * 0.28f, cy - r * 0.36f, r * 0.32f, r * 0.2f);
  nvgFillColor(vg, nvgRGBAf(1, 1, 1, on ? 0.6f : 0.45f)); nvgFill(vg);
}

// RackPanel::DrawKnob (RackPanel.cpp:613) for the GAIN knob def: a big grey cap with a wavy
// (fluted) outline catching a bright rim of light, sitting on a black flared skirt, the ring
// of eleven LEDs around it; a dark groove marks the value position.
void DrawGainKnob(NVGcontext* vg, float cx, float cy, float s, double v, bool skirtShadow,
                  float ledScale, float glowScale, float ringScale, float markScale) {
  const float r = 26 * s;              // d = 52 (kKnobs[kGain]) -> r = d/2 * s
  const float rs = r * 1.3f;           // d.detent == false -> skirt 1.3 * r
  if (skirtShadow)
    shadow(vg, cx - rs, cy - rs, 2 * rs, 2 * rs, rs, 6 * s, 3 * s, 0.75f);
  nvgBeginPath(vg); nvgCircle(vg, cx, cy, rs);   // the black flared skirt
  nvgFillPaint(vg, nvgRadialGradient(vg, cx, cy - r * 0.2f, r * 0.9f, rs,
                                     nvgRGBf(0.02f, 0.02f, 0.02f), nvgRGBf(0.07f, 0.07f, 0.075f)));
  nvgFill(vg);
  // no printed scale (ticks == 0) and no arc text (arc == nullptr) on the GAIN knob
  const float ringR = r + 12 * s * ringScale;   // LED centres; pulled out a little at tiny sizes
  for (int i = 0; i < 11; ++i) {       // d.ring: the eleven-LED value ring
    const float a = (float)((-135 + 27.0 * i) * kPi / 180.0);
    led(vg, cx + ringR * std::sin(a), cy - ringR * std::cos(a), 3.4f * s * ledScale,
        v > 0.001 && i <= (int)std::lround(v * 10), green(0.78f, 0.55f), 1.f, glowScale);
  }
  // the cap: ten shallow flutes. A valued knob (d.detent == false) sits at its parameter's
  // position (-135..+135 degrees) with a mark.
  const float posDeg = (float)(-135.0 + 270.0 * std::max(0.0, std::min(1.0, v)));
  const float spin = posDeg * kPi / 180.f;
  auto flutes = [&](float rad) {
    nvgBeginPath(vg);
    const int N = 120;
    for (int i = 0; i <= N; ++i) {
      const float t = 2 * kPi * i / N, rr = rad * (1.f - 0.045f * std::pow(0.5f * (1.f - std::cos(10 * (t - spin))), 3.f));
      if (i == 0) nvgMoveTo(vg, cx + rr * std::sin(t), cy - rr * std::cos(t)); else nvgLineTo(vg, cx + rr * std::sin(t), cy - rr * std::cos(t));
    }
    nvgClosePath(vg);
  };
  shadow(vg, cx - r, cy - r, 2 * r, 2 * r, r, 3 * s, 2 * s, 0.8f);
  flutes(r + 0.8f * s);                // the outline cut
  nvgFillColor(vg, nvgRGBAf(0, 0, 0, 0.8f)); nvgFill(vg);
  flutes(r);
  nvgFillPaint(vg, nvgLinearGradient(vg, cx - r * 0.7f, cy - r * 0.8f, cx + r * 0.6f, cy + r * 0.9f,
                                     nvgRGBf(0.80f, 0.81f, 0.82f), nvgRGBf(0.46f, 0.47f, 0.49f)));
  nvgFill(vg);
  flutes(r);                           // a shallow dish: face darkens to the middle
  nvgFillPaint(vg, nvgRadialGradient(vg, cx, cy, r * 0.3f, r * 0.95f,
                                     nvgRGBAf(0, 0, 0, 0.14f), nvgRGBAf(1, 1, 1, 0.08f)));
  nvgFill(vg);
  flutes(r - 0.9f * s);                // the bright bevel rim
  nvgStrokePaint(vg, nvgLinearGradient(vg, cx, cy - r, cx, cy + r, nvgRGBAf(1, 1, 1, 0.95f), nvgRGBAf(1, 1, 1, 0.75f)));
  nvgStrokeWidth(vg, 1.8f * s); nvgStroke(vg);
  const float a = posDeg * kPi / 180.f;   // the position mark: a dark groove from near the centre to the rim
  nvgBeginPath(vg);
  nvgMoveTo(vg, cx + r * 0.30f * std::sin(a), cy - r * 0.30f * std::cos(a));
  nvgLineTo(vg, cx + r * 0.86f * std::sin(a), cy - r * 0.86f * std::cos(a));
  nvgStrokeColor(vg, nvgRGBAf(0.08f, 0.08f, 0.09f, 0.9f));
  nvgStrokeWidth(vg, std::max(1.5f, 0.09f * r * markScale));
  nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
}

}  // namespace

// ---------------------------------------------------------------- harness
void SavePPM(const char* path, int w, int h) {
  std::vector<unsigned char> px((size_t)w * h * 3);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, px.data());
  FILE* f = fopen(path, "wb");
  fprintf(f, "P6\n%d %d\n255\n", w, h);
  for (int y = h - 1; y >= 0; --y) fwrite(&px[(size_t)y * w * 3], 1, w * 3, f);   // GL origin is bottom-left
  fclose(f);
  printf("wrote %s (%dx%d)\n", path, w, h);
}

int main(int argc, char** argv) {
  const int N = argc > 1 ? atoi(argv[1]) : 1024;
  const double v = argc > 2 ? atof(argv[2]) : 0.64;       // 7 of the 11 LEDs lit, the mark just right of 12
  const bool white = argc > 3 && !strcmp(argv[3], "white");
  const char* outPath = argc > 4 ? argv[4] : "/tmp/knob.ppm";
  float ledScale = 1.f, glowScale = 1.f, ringScale = 1.f, markScale = 1.f;
  bool skirtShadow = false;
  for (int i = 5; i < argc; ++i) {
    if (!strcmp(argv[i], "--shadow")) skirtShadow = true;
    else if (!strcmp(argv[i], "--led") && i + 1 < argc) ledScale = (float)atof(argv[++i]);
    else if (!strcmp(argv[i], "--glow") && i + 1 < argc) glowScale = (float)atof(argv[++i]);
    else if (!strcmp(argv[i], "--ring") && i + 1 < argc) ringScale = (float)atof(argv[++i]);
    else if (!strcmp(argv[i], "--mark") && i + 1 < argc) markScale = (float)atof(argv[++i]);
  }

  Display* dpy = XOpenDisplay(nullptr);
  if (!dpy) { fprintf(stderr, "no X display (run under Xvfb)\n"); return 1; }
  static int att[] = {GLX_RGBA, GLX_DOUBLEBUFFER, GLX_STENCIL_SIZE, 8, None};   // NanoVG strokes need the stencil
  XVisualInfo* vi = glXChooseVisual(dpy, 0, att);
  if (!vi) { fprintf(stderr, "no GLX visual with a stencil buffer\n"); return 1; }
  GLXContext ctx = glXCreateContext(dpy, vi, nullptr, True);
  Window root = RootWindow(dpy, vi->screen);
  Colormap cmap = XCreateColormap(dpy, root, vi->visual, AllocNone);
  XSetWindowAttributes swa = {};
  swa.colormap = cmap;
  swa.background_pixel = 0;
  swa.border_pixel = 0;
  Window win = XCreateWindow(dpy, root, 0, 0, N, N, 0, vi->depth, InputOutput, vi->visual,
                             CWColormap | CWBackPixel | CWBorderPixel, &swa);
  glXMakeCurrent(dpy, win, ctx);

  NVGcontext* vg = nvgCreateGL2(NVG_ANTIALIAS | NVG_STENCIL_STROKES);
  if (!vg) { fprintf(stderr, "nvgCreateGL2 failed\n"); return 1; }

  glDisable(GL_DITHER);                                  // deterministic 8-bit pixel values for the alpha recovery
  glViewport(0, 0, N, N);
  glClearColor(white ? 1.f : 0.f, white ? 1.f : 0.f, white ? 1.f : 0.f, 1.f);
  glClear(GL_COLOR_BUFFER_BIT);

  nvgBeginFrame(vg, (float)N, (float)N, 1.f);
  // the knob fills the canvas: LED centres at r + 12 s = 38 s units, the lit LEDs' bloom fades
  // to nothing at r_led * 3.2 = 10.88 s -> the content reaches 48.88 s from the centre, and the
  // canvas is 99 s wide (s = N / 99), so the bloom fades out just inside the border.
  const float s = N / 99.f;
  DrawGainKnob(vg, N * 0.5f, N * 0.5f, s, v, skirtShadow, ledScale, glowScale, ringScale, markScale);
  nvgEndFrame(vg);
  glFinish();

  SavePPM(outPath, N, N);
  nvgDeleteGL2(vg);
  return 0;
}
