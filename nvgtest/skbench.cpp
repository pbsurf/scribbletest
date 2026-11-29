// skbench: Skia counterpart of nvgtest, for comparing nanovgXC performance w/ Skia
// - renders a subset of nvgtest's scenes (same names, same geometry) w/ Skia's CPU rasterizer into an N32 premul
//  raster surface (the fast path; nanovgXC/example/skia-test used kUnpremul_SkAlphaType); PNG output for checking
//  that both programs draw the same thing
// - `--bench N`: like nvgtest --bench, but Skia rasterizes as it draws, so the only meaningful number is "total" =
//  whole frame (clear + build paths + draw); compare w/ nvgtest --sw 1 "total"
// - `--gpu 1`: Skia Ganesh GL (EGL surfaceless context like nvgtest) into an offscreen surface (--msaa N samples,
//  --dmsaa 1 for dynamic MSAA); "flush" = flushAndSubmit + glFinish (where Skia does its real work: tessellation,
//  mask/atlas rendering, GL calls), "cpu" = recording (draw calls up to the flush), "total" = both; compare w/
//  nvgtest (GL) total
// - paths rebuilt every frame are marked volatile (as Skia recommends; no attempt to cache their masks/tessellations)
// - Skia: prebuilt static lib from rust-skia (see Makefile.skia)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <fnmatch.h>
#include <sys/stat.h>
#include <vector>
#include <algorithm>

#include "include/core/SkCanvas.h"
#include "include/core/SkSurface.h"
#include "include/core/SkPaint.h"
#include "include/core/SkPath.h"
#include "include/core/SkPathBuilder.h"
#include "include/core/SkRRect.h"
#include "include/core/SkFont.h"
#include "include/core/SkFontMgr.h"
#include "include/core/SkTypeface.h"
#include "include/effects/SkGradient.h"
#include "include/effects/SkDashPathEffect.h"
#include "include/ports/SkFontMgr_empty.h"
#include "include/core/SkSurfaceProps.h"
#include "include/gpu/ganesh/GrDirectContext.h"
#include "include/gpu/ganesh/SkSurfaceGanesh.h"
#include "include/gpu/ganesh/gl/GrGLDirectContext.h"
#include "include/gpu/ganesh/gl/GrGLInterface.h"
#include "include/gpu/ganesh/gl/GrGLAssembleInterface.h"
#include <EGL/egl.h>
#include <EGL/eglext.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#define NANOSVG_IMPLEMENTATION
#include "nanosvg.h"

#ifndef NVGTEST_DATA_DIRS
#error "NVGTEST_DATA_DIRS (':'-separated list of directories w/ data files) must be defined"
#endif

static const char* dataDir = NULL;

static const char* findData(const char* name)
{
  static char path[1024];
  const char* dirs = dataDir ? dataDir : NVGTEST_DATA_DIRS;
  while(*dirs) {
    const char* end = strchr(dirs, ':');
    int n = end ? (int)(end - dirs) : (int)strlen(dirs);
    snprintf(path, sizeof(path), "%.*s/%s", n, dirs, name);
    struct stat st;
    if(stat(path, &st) == 0)
      return path;
    dirs += n + (end ? 1 : 0);
  }
  return NULL;
}

// RGBA bytes (as in NVGcolor / nanosvg) -> SkColor
static SkColor rgba(int r, int g, int b, int a) { return SkColorSetARGB(a, r, g, b); }
static SkColor colUint(unsigned int c) { return SkColorSetARGB(c >> 24, c & 0xff, (c >> 8) & 0xff, (c >> 16) & 0xff); }

static float hue(float h, float m1, float m2)
{
  if(h < 0) h += 1;
  if(h > 1) h -= 1;
  if(h < 1.0f/6.0f) return m1 + (m2 - m1)*h*6.0f;
  if(h < 3.0f/6.0f) return m2;
  if(h < 4.0f/6.0f) return m1 + (m2 - m1)*(2.0f/3.0f - h)*6.0f;
  return m1;
}

// same as nvgHSLA (incl. rounding of nvgRGBAf -> bytes)
static SkColor hsla(float h, float s, float l, unsigned char a)
{
  h = fmodf(h, 1.0f);
  if(h < 0) h += 1;
  float m2 = l <= 0.5f ? l*(1 + s) : l + s - l*s;
  float m1 = 2*l - m2;
  auto c = [](float x) { return (int)(std::min(std::max(x, 0.0f), 1.0f)*255.0f + 0.5f); };
  return SkColorSetARGB(a, c(hue(h + 1.0f/3.0f, m1, m2)), c(hue(h, m1, m2)), c(hue(h - 1.0f/3.0f, m1, m2)));
}

static SkPaint fillPaint(SkColor c)
{
  SkPaint p(SkColor4f::FromColor(c));
  p.setAntiAlias(true);
  return p;
}

static SkPaint strokePaint(SkColor c, float width)
{
  SkPaint p = fillPaint(c);
  p.setStyle(SkPaint::kStroke_Style);
  p.setStrokeWidth(width);
  return p;
}

// paths built for a single frame are volatile (Skia GPU then doesn't try to cache them)
static SkPath detachPath(SkPathBuilder& pb, bool isVolatile = true)
{
  pb.setIsVolatile(isVolatile);
  return pb.detach();
}

// text

static char ascii[96];
static const char* asciiFrom(int offset) { return ascii + (offset % 95); }
static sk_sp<SkTypeface> typeface;

static SkFont makeFont(float size)
{
  SkFont font(typeface, size);
  // like nanovg: unhinted, subpixel positioning
  font.setSubpixel(true);
  font.setHinting(SkFontHinting::kNone);
  font.setEdging(SkFont::Edging::kAntiAlias);
  return font;
}

static void textPage(SkCanvas* c, int w, int h, float size)
{
  SkFont font = makeFont(size);
  SkPaint p = fillPaint(SK_ColorBLACK);
  int line = 0;
  for(float y = size; y < h + size; y += size*1.2f, ++line)
    c->drawString(asciiFrom(line*13), 4 - (line % 7)*size, y, font, p);
}

static void sceneTextPage8(SkCanvas* c, int w, int h) { textPage(c, w, h, 8); }
static void sceneTextPage12(SkCanvas* c, int w, int h) { textPage(c, w, h, 12); }
static void sceneTextPage24(SkCanvas* c, int w, int h) { textPage(c, w, h, 24); }

static void sceneTextSizes(SkCanvas* c, int w, int h)
{
  static const float sizes[] = {6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 18, 20, 24, 28, 32, 40, 48};
  int n = sizeof(sizes)/sizeof(sizes[0]);
  float y = 4;
  SkPaint p = fillPaint(SK_ColorBLACK);
  for(int pass = 0; pass < 2; ++pass) {
    for(int ii = 0; ii < n; ++ii) {
      y += sizes[ii]*1.25f;
      c->drawString(pass ? asciiFrom(sizes[ii] > 16 ? 47 : 0) : ascii, 8, y, makeFont(sizes[ii]), p);
    }
    if(pass == 0) {
      c->translate(1.0f/3, 1.0f/3);
      y += 8;
    }
  }
}

// SVG scenes

struct SvgDoc { const char* file; NSVGimage* image; float bounds[4]; int failed; };
static SvgDoc svgTiger = {"tiger.svg"};
static SvgDoc svgOpt = {"Opt_page1.svg"};
static SvgDoc svgIntro = {"Intro.svg"};

static NSVGimage* loadSvg(SvgDoc* doc)
{
  if(doc->image || doc->failed)
    return doc->image;
  const char* path = findData(doc->file);
  doc->image = path ? nsvgParseFromFile(path, "px", 96.0f) : NULL;
  if(!doc->image) {
    fprintf(stderr, "skbench: unable to load %s\n", doc->file);
    doc->failed = 1;
    return NULL;
  }
  const float* vx = doc->image->viewXform;
  float* b = doc->bounds;
  b[0] = b[1] = 1E10f; b[2] = b[3] = -1E10f;
  for(NSVGshape* shape = doc->image->shapes; shape; shape = shape->next) {
    if(shape->fill.type == NSVG_PAINT_NONE && shape->stroke.type == NSVG_PAINT_NONE) continue;
    b[0] = fminf(b[0], vx[0]*shape->bounds[0] + vx[4]);
    b[1] = fminf(b[1], vx[3]*shape->bounds[1] + vx[5]);
    b[2] = fmaxf(b[2], vx[0]*shape->bounds[2] + vx[4]);
    b[3] = fmaxf(b[3], vx[3]*shape->bounds[3] + vx[5]);
  }
  return doc->image;
}

// cached paths (--cache-paths 1): built once, like a Skia app that keeps its SkPaths; default is to rebuild every
//  frame, like nanovg (which has no retained paths)
static bool cachePaths = false;
static std::vector<SkPath> svgPathCache[3];

static SkPath svgShapePath(NSVGshape* shape)
{
  SkPathBuilder pb(shape->fillRule == NSVG_FILLRULE_EVENODD ? SkPathFillType::kEvenOdd : SkPathFillType::kWinding);
  for(NSVGpath* path = shape->paths; path != NULL; path = path->next) {
    pb.moveTo(path->pts[0], path->pts[1]);
    for(int i = 1; i < path->npts-1; i += 3) {
      float* p = &path->pts[i*2];
      if(fabsf((p[2] - p[0])*(p[5] - p[1]) - (p[4] - p[0])*(p[3] - p[1])) < 0.001f)
        pb.lineTo(p[4], p[5]);
      else
        pb.cubicTo(p[0], p[1], p[2], p[3], p[4], p[5]);
    }
    if(path->closed)
      pb.close();
  }
  return detachPath(pb, !cachePaths);
}

// same as nsvgRender() in nvgtest.c
static void nsvgRender(SkCanvas* c, NSVGimage* image, std::vector<SkPath>* cache)
{
  static const SkPaint::Cap nsvgCap[] = {SkPaint::kButt_Cap, SkPaint::kRound_Cap, SkPaint::kSquare_Cap};
  static const SkPaint::Join nsvgJoin[] = {SkPaint::kMiter_Join, SkPaint::kRound_Join, SkPaint::kBevel_Join};
  const float* t = image->viewXform;
  c->save();
  c->concat(SkMatrix::MakeAll(t[0], t[2], t[4], t[1], t[3], t[5], 0, 0, 1));
  bool fillCache = cache && cache->empty();
  size_t idx = 0;
  for(NSVGshape* shape = image->shapes; shape != NULL; shape = shape->next) {
    if(!shape->paths || (shape->fill.type == NSVG_PAINT_NONE && shape->stroke.type == NSVG_PAINT_NONE)) continue;
    SkPath built;
    if(cache && fillCache) cache->push_back(svgShapePath(shape));
    else if(!cache) built = svgShapePath(shape);
    const SkPath& path = cache ? (*cache)[idx++] : built;
    if(shape->fill.type == NSVG_PAINT_COLOR || shape->fill.type == NSVG_PAINT_LINEAR_GRADIENT) {
      SkPaint p = fillPaint(colUint(shape->fill.color));
      if(shape->fill.type == NSVG_PAINT_LINEAR_GRADIENT) {
        NSVGgradient* g = shape->fill.gradient;
        NSVGgradientStop* s0 = &g->stops[0];
        NSVGgradientStop* s1 = &g->stops[g->nstops > 1 ? 1 : 0];
        float* gt = g->xform;
        float x0 = gt[4], y0 = gt[5], dx = gt[2], dy = gt[3];
        SkPoint pts[2] = {{x0 + s0->offset*dx, y0 + s0->offset*dy}, {x0 + s1->offset*dx, y0 + s1->offset*dy}};
        SkColor4f cols[2] = {SkColor4f::FromColor(colUint(s0->color)), SkColor4f::FromColor(colUint(s1->color))};
        p.setColor(SK_ColorBLACK);
        p.setShader(SkShaders::LinearGradient(pts, SkGradient(SkGradient::Colors(cols, SkTileMode::kClamp), {})));
      }
      c->drawPath(path, p);
    }
    if(shape->stroke.type == NSVG_PAINT_COLOR) {
      SkPaint p = strokePaint(colUint(shape->stroke.color), shape->strokeWidth);
      p.setStrokeCap(nsvgCap[(int)shape->strokeLineCap]);
      p.setStrokeJoin(nsvgJoin[(int)shape->strokeLineJoin]);
      c->drawPath(path, p);
    }
  }
  c->restore();
}

static void svgScene(SkCanvas* c, int w, int h, SvgDoc* doc, float zoom, float fx, float fy)
{
  NSVGimage* image = loadSvg(doc);
  if(!image) return;
  const float* b = doc->bounds;
  float bw = b[2] - b[0], bh = b[3] - b[1];
  float s = zoom*fminf(w/bw, h/bh);
  c->save();
  c->translate(w/2.0f, h/2.0f);
  c->scale(s, s);
  c->translate(-(b[0] + fx*bw), -(b[1] + fy*bh));
  nsvgRender(c, image, cachePaths ? &svgPathCache[doc == &svgTiger ? 0 : (doc == &svgOpt ? 1 : 2)] : NULL);
  c->restore();
}

static void sceneSvgTiger(SkCanvas* c, int w, int h) { svgScene(c, w, h, &svgTiger, 1, 0.5f, 0.5f); }
static void sceneSvgTigerZ3(SkCanvas* c, int w, int h) { svgScene(c, w, h, &svgTiger, 3, 0.45f, 0.4f); }
static void sceneWriteOpt(SkCanvas* c, int w, int h) { svgScene(c, w, h, &svgOpt, 1, 0.5f, 0.5f); }
static void sceneWriteOptZ4(SkCanvas* c, int w, int h) { svgScene(c, w, h, &svgOpt, 4, 0.4f, 0.3f); }
static void sceneWriteIntro(SkCanvas* c, int w, int h) { svgScene(c, w, h, &svgIntro, 1, 0.5f, 0.5f); }
static void sceneWriteIntroZ4(SkCanvas* c, int w, int h) { svgScene(c, w, h, &svgIntro, 4, 0.5f, 0.15f); }

// synthetic path scenes (same as nvgtest.c)

static void scenePathsSmall(SkCanvas* c, int w, int h)
{
  SkPaint p = fillPaint(rgba(0, 0, 255, 128));
  for(int y = 0; y < h; y += 20) {
    for(int x = 0; x < w; x += 20) {
      SkPathBuilder pb;
      pb.moveTo(x, y);
      for(int dy = 0; dy < 50; dy += 3)
        pb.lineTo(x + 4*(dy%2), y + dy);
      pb.lineTo(x + 8, y + 50);
      pb.lineTo(x + 8, y);
      pb.close();
      c->drawPath(detachPath(pb), p);
    }
  }
}

static void scenePathsBig(SkCanvas* c, int w, int h)
{
  float R = 0.4f*fminf(w, h);
  for(int k = 0; k < 6; ++k) {
    float cx = w*(0.25f + 0.25f*(k % 3)), cy = h*(0.35f + 0.3f*(k / 3));
    SkPathBuilder pb;
    for(int ii = 0; ii < 360; ++ii) {
      float a = ii*2*M_PI/360;
      float r = R*(0.65f + 0.35f*sinf(7*a + k));
      ii ? pb.lineTo(cx + r*cosf(a), cy + r*sinf(a)) : pb.moveTo(cx + r*cosf(a), cy + r*sinf(a));
    }
    pb.close();
    c->drawPath(detachPath(pb), fillPaint(hsla(k/6.0f, 0.7f, 0.5f, 100)));
  }
}

static void scenePathsAxis(SkCanvas* c, int w, int h)
{
  int ii = 0;
  for(float y = 4.3f; y < h - 40; y += 37.7f) {
    for(float x = 4.1f; x < w - 120; x += 123.3f, ++ii) {
      float rw = 20 + (ii*37 % 100), rh = 8 + (ii*13 % 28);
      SkPaint p = fillPaint(hsla((ii % 17)/17.0f, 0.6f, 0.45f, ii % 2 ? 255 : 160));
      SkRect r = SkRect::MakeXYWH(x, y, rw, rh);
      if(ii % 3 == 0)
        c->drawRect(r, p);
      else {
        float rad = ii % 3 == 1 ? 3 : rh/2;
        c->drawRRect(SkRRect::MakeRectXY(r, rad, rad), p);
      }
      // nanovg draws both thin rects as one path
      SkPathBuilder pb;
      pb.addRect(SkRect::MakeXYWH(x + rw + 3.5f, y, ii % 2 ? 1 : 0.5f, rh));
      pb.addRect(SkRect::MakeXYWH(x, y + rh + 2.25f, rw, ii % 2 ? 1 : 0.5f));
      c->drawPath(detachPath(pb), fillPaint(SK_ColorBLACK));
    }
  }
}

static void scenePathsStrokes(SkCanvas* c, int w, int h)
{
  static const float widths[] = {0.25f, 0.5f, 1, 1.5f, 2, 3, 5, 10, 20};
  static const SkPaint::Cap caps[] = {SkPaint::kButt_Cap, SkPaint::kRound_Cap, SkPaint::kSquare_Cap};
  static const SkPaint::Join joins[] = {SkPaint::kMiter_Join, SkPaint::kRound_Join, SkPaint::kBevel_Join};
  static const float dashes[] = {12, 6, 3, 6};
  for(int ii = 0; ii < 9; ++ii) {
    float cx = 60 + ii*(w - 120)/8.0f, cy = 80;
    SkPathBuilder pb;
    for(int jj = 0; jj < 12; ++jj) {
      float a = jj*M_PI/12;
      pb.moveTo(cx, cy);
      pb.lineTo(cx + 55*cosf(a), cy + 55*sinf(a));
    }
    c->drawPath(detachPath(pb), strokePaint(rgba(0, 0, 0, 220), widths[ii]));
  }
  for(int ii = 0; ii < 9; ++ii) {
    float y0 = 180 + ii*((h - 260)/9.0f);
    SkPaint p = strokePaint(hsla(ii/9.0f, 0.6f, 0.4f, 200), 2 + 2*ii);
    p.setStrokeCap(caps[ii % 3]);
    p.setStrokeJoin(joins[ii / 3]);
    if(ii == 8) p.setPathEffect(SkDashPathEffect::Make(dashes, 0));
    SkPathBuilder pb;
    for(int jj = 0; jj < 10; ++jj) {
      float x = 40 + jj*(w*0.6f/10), y = y0 + (jj % 2 ? 40 : 0) + 0.3f*jj;
      jj ? pb.lineTo(x, y) : pb.moveTo(x, y);
    }
    c->drawPath(detachPath(pb), p);
  }
  for(int ii = 0; ii < 6; ++ii) {
    SkPathBuilder pb;
    pb.addCircle(w*0.82f, h*0.5f, 15 + ii*0.03f*w);
    c->drawPath(detachPath(pb), strokePaint(rgba(20, 20, 160, 220), widths[ii + 2]));
  }
}

typedef void (*SceneFn)(SkCanvas* c, int w, int h);
struct Scene { const char* name; SceneFn fn; };

static const Scene scenes[] = {
  {"text_sizes", sceneTextSizes},
  {"text_page8", sceneTextPage8},
  {"text_page12", sceneTextPage12},
  {"text_page24", sceneTextPage24},
  {"svg_tiger", sceneSvgTiger},
  {"svg_tiger_z3", sceneSvgTigerZ3},
  {"write_opt", sceneWriteOpt},
  {"write_opt_z4", sceneWriteOptZ4},
  {"write_intro", sceneWriteIntro},
  {"write_intro_z4", sceneWriteIntroZ4},
  {"paths_small", scenePathsSmall},
  {"paths_big", scenePathsBig},
  {"paths_axis", scenePathsAxis},
  {"paths_strokes", scenePathsStrokes},
};
static const int nScenes = sizeof(scenes)/sizeof(scenes[0]);

// rendering

struct Renderer {
  sk_sp<SkSurface> surface;
  sk_sp<GrDirectContext> gr;  // NULL for CPU rendering
  int w, h;
  int repeat;
};

static double nowSec(void);

// GL context

static EGLDisplay eglDpy = EGL_NO_DISPLAY;
static EGLContext eglCtx = EGL_NO_CONTEXT;
typedef void (*PFNGLFINISH)(void);
typedef const unsigned char* (*PFNGLGETSTRING)(unsigned int);
static PFNGLFINISH pglFinish = NULL;

#ifdef NVGTEST_GLES
// GLES 3 context w/ small pbuffer surface (Android; same as nvgtest)
static bool initGL(void)
{
  eglDpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
  if(eglDpy == EGL_NO_DISPLAY || !eglInitialize(eglDpy, NULL, NULL)) {
    fprintf(stderr, "skbench: unable to initialize EGL display\n");
    return false;
  }
  const EGLint cfgattribs[] = { EGL_RENDERABLE_TYPE, 0x40 /*EGL_OPENGL_ES3_BIT_KHR*/, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
      EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
  EGLConfig cfg;
  EGLint ncfg = 0;
  if(!eglChooseConfig(eglDpy, cfgattribs, &cfg, 1, &ncfg) || ncfg < 1) {
    fprintf(stderr, "skbench: no suitable EGL config (error 0x%x)\n", eglGetError());
    return false;
  }
  const EGLint surfattribs[] = { EGL_WIDTH, 16, EGL_HEIGHT, 16, EGL_NONE };
  EGLSurface surf = eglCreatePbufferSurface(eglDpy, cfg, surfattribs);
  const EGLint ctxattribs[] = { EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE };
  eglCtx = eglCreateContext(eglDpy, cfg, EGL_NO_CONTEXT, ctxattribs);
  if(surf == EGL_NO_SURFACE || eglCtx == EGL_NO_CONTEXT || !eglMakeCurrent(eglDpy, surf, surf, eglCtx)) {
    fprintf(stderr, "skbench: unable to create EGL context (error 0x%x)\n", eglGetError());
    return false;
  }
  pglFinish = (PFNGLFINISH)eglGetProcAddress("glFinish");
  return pglFinish != NULL;
}
#else
// highest core profile version we can get (Skia uses newer features if available), unlike nvgtest's 3.3
static bool initGL(void)
{
  eglDpy = eglGetPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, NULL);
  if(eglDpy == EGL_NO_DISPLAY || !eglInitialize(eglDpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)) {
    fprintf(stderr, "skbench: unable to initialize EGL surfaceless display\n");
    return false;
  }
  static const int versions[][2] = {{4, 6}, {4, 5}, {4, 3}, {4, 1}, {3, 3}};
  for(auto& v : versions) {
    const EGLint ctxattribs[] = { EGL_CONTEXT_MAJOR_VERSION, v[0], EGL_CONTEXT_MINOR_VERSION, v[1],
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE };
    eglCtx = eglCreateContext(eglDpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, ctxattribs);
    if(eglCtx != EGL_NO_CONTEXT) break;
  }
  if(eglCtx == EGL_NO_CONTEXT || !eglMakeCurrent(eglDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, eglCtx)) {
    fprintf(stderr, "skbench: unable to create EGL context (error 0x%x)\n", eglGetError());
    return false;
  }
  pglFinish = (PFNGLFINISH)eglGetProcAddress("glFinish");
  return pglFinish != NULL;
}
#endif

static void renderScene(Renderer* r, const Scene* scene, double* tFlush = NULL)
{
  SkCanvas* c = r->surface->getCanvas();
  c->clear(SK_ColorWHITE);
  for(int ii = 0; ii < r->repeat; ++ii) {
    c->save();
    scene->fn(c, r->w, r->h);
    c->restore();
  }
  if(tFlush) *tFlush = nowSec();
  if(r->gr) {
    r->gr->flushAndSubmit(r->surface.get(), GrSyncCpu::kYes);
    pglFinish();
  }
}

static int saveScene(Renderer* r, const char* path)
{
  std::vector<unsigned char> px((size_t)r->w*r->h*4);
  SkImageInfo info = SkImageInfo::Make(r->w, r->h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
  if(!r->surface->readPixels(info, px.data(), r->w*4, 0, 0))
    return 0;
  return stbi_write_png(path, r->w, r->h, 4, px.data(), r->w*4);
}

static double nowSec(void)
{
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec*1E-9;
}

static void benchScene(Renderer* r, const Scene* scene, int nframes, int warmup)
{
  std::vector<double> total(nframes), flush(nframes), cpu(nframes);
  for(int ii = -warmup; ii < nframes; ++ii) {
    double t0 = nowSec(), t1 = 0;
    renderScene(r, scene, &t1);
    double t2 = nowSec();
    if(ii >= 0) { total[ii] = (t2 - t0)*1E3; flush[ii] = (t2 - t1)*1E3; cpu[ii] = (t1 - t0)*1E3; }
  }
  std::sort(total.begin(), total.end());
  std::sort(flush.begin(), flush.end());
  std::sort(cpu.begin(), cpu.end());
  printf("%-14s total med %8.3f min %8.3f ms  flush med %8.3f  cpu med %8.3f\n", scene->name,
      total[nframes/2], total[0], flush[nframes/2], cpu[nframes/2]);
  fflush(stdout);
}

static void usage(void)
{
  printf("usage: skbench [options]   render scenes w/ Skia CPU rasterizer to PNGs (or time them w/ --bench)\n"
         "options (same meaning as nvgtest where applicable):\n"
         "  --out DIR, --scene PATTERN, --list, --data DIR, --size WxH, --bench N, --warmup N, --repeat K, --font PATH\n"
         "  --cache-paths 0|1   build SVG SkPaths once instead of every frame (default 0)\n"
         "  --gpu 0|1           render w/ Skia Ganesh GL instead of CPU (default 0)\n"
         "  --msaa N            GPU: MSAA sample count (default 0)\n"
         "  --dmsaa 0|1         GPU: dynamic MSAA (default 0)\n");
}

int main(int argc, char* argv[])
{
  const char* outDir = ".";
  const char* sceneNames[64];
  int nSceneNames = 0;
  int gpu = 0, msaa = 0, dmsaa = 0;
  int w = 1024, h = 1024, bench = 0, warmup = 10, repeat = 1;
  const char* fontPath = NULL;

  for(int ii = 1; ii < argc; ++ii) {
    const char* arg = argv[ii];
    const char* val = ii + 1 < argc ? argv[ii + 1] : NULL;
    if(strcmp(arg, "--list") == 0) {
      for(int jj = 0; jj < nScenes; ++jj)
        printf("%s\n", scenes[jj].name);
      return 0;
    }
    else if(strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) { usage(); return 0; }
    else if(!val) { usage(); return 2; }
    else if(strcmp(arg, "--out") == 0) outDir = val;
    else if(strcmp(arg, "--scene") == 0 && nSceneNames < 64) sceneNames[nSceneNames++] = val;
    else if(strcmp(arg, "--size") == 0) sscanf(val, "%dx%d", &w, &h);
    else if(strcmp(arg, "--bench") == 0) bench = atoi(val);
    else if(strcmp(arg, "--warmup") == 0) warmup = atoi(val);
    else if(strcmp(arg, "--repeat") == 0) repeat = atoi(val);
    else if(strcmp(arg, "--font") == 0) fontPath = val;
    else if(strcmp(arg, "--data") == 0) dataDir = val;
    else if(strcmp(arg, "--gpu") == 0) gpu = atoi(val);
    else if(strcmp(arg, "--msaa") == 0) msaa = atoi(val);
    else if(strcmp(arg, "--dmsaa") == 0) dmsaa = atoi(val);
    else if(strcmp(arg, "--cache-paths") == 0) cachePaths = atoi(val) != 0;
    else { usage(); return 2; }
    ++ii;
  }

  for(int c = 32; c < 127; ++c)
    ascii[c - 32] = (char)c;
  ascii[95] = '\0';

  const Scene* selected[64];
  int nselected = 0;
  if(nSceneNames == 0) {
    for(int jj = 0; jj < nScenes; ++jj)
      selected[nselected++] = &scenes[jj];
  }
  for(int ii = 0; ii < nSceneNames; ++ii) {
    int found = 0;
    for(int jj = 0; jj < nScenes && nselected < 64; ++jj) {
      if(fnmatch(sceneNames[ii], scenes[jj].name, 0) == 0) { selected[nselected++] = &scenes[jj]; found = 1; }
    }
    if(!found) { fprintf(stderr, "skbench: no scene matches %s\n", sceneNames[ii]); return 2; }
  }

  if(!fontPath)
    fontPath = findData("Roboto-Regular.ttf");
  sk_sp<SkFontMgr> fontMgr = SkFontMgr_New_Custom_Empty();
  typeface = fontPath ? fontMgr->makeFromFile(fontPath) : nullptr;
  if(!typeface) {
    fprintf(stderr, "skbench: unable to load font %s\n", fontPath ? fontPath : "Roboto-Regular.ttf");
    return 1;
  }

  Renderer r;
  r.w = w; r.h = h; r.repeat = repeat > 0 ? repeat : 1;
  // no color space: legacy blending of sRGB-encoded values, so compare w/ nvgtest --srgb 0 (Skia has no
  //  equivalent of NVG_SRGB, i.e., sRGB storage w/ linear blending, short of a higher precision surface)
  if(gpu) {
    if(!initGL()) return 1;
    sk_sp<const GrGLInterface> iface = GrGLMakeAssembledInterface(NULL,
        [](void*, const char name[]) { return (GrGLFuncPtr)eglGetProcAddress(name); });
    r.gr = iface ? GrDirectContexts::MakeGL(iface) : nullptr;
    if(!r.gr) { fprintf(stderr, "skbench: GrDirectContexts::MakeGL failed\n"); return 1; }
    SkSurfaceProps props(dmsaa ? SkSurfaceProps::kDynamicMSAA_Flag : 0, kUnknown_SkPixelGeometry);
    r.surface = SkSurfaces::RenderTarget(r.gr.get(), skgpu::Budgeted::kNo, SkImageInfo::MakeN32Premul(w, h), msaa,
        kTopLeft_GrSurfaceOrigin, &props);
    PFNGLGETSTRING getString = (PFNGLGETSTRING)eglGetProcAddress("glGetString");
    fprintf(stderr, "skbench: Skia Ganesh %s (%s), msaa %d, dmsaa %d, cache paths %d, %dx%d\n",
        getString(0x1F01), getString(0x1F02), msaa, dmsaa, cachePaths, w, h);
  }
  else {
    r.surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(w, h));
    fprintf(stderr, "skbench: Skia raster, cache paths %d, %dx%d\n", cachePaths, w, h);
  }
  if(!r.surface) { fprintf(stderr, "skbench: unable to create surface\n"); return 1; }

  int result = 0;
  if(!bench)
    mkdir(outDir, 0755);
  for(int ii = 0; ii < nselected; ++ii) {
    if(bench)
      benchScene(&r, selected[ii], bench, warmup);
    else {
      char path[1024];
      snprintf(path, sizeof(path), "%s/%s.png", outDir, selected[ii]->name);
      renderScene(&r, selected[ii]);
      if(!saveScene(&r, path)) {
        fprintf(stderr, "skbench: error writing %s\n", path);
        result = 1;
      }
    }
  }
  return result;
}
